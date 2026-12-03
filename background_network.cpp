#include "background_network.h"

#include <QCoreApplication>
#include <QHash>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkRequest>
#include <QObject>
#include <QSet>
#include <QThread>

#include <atomic>
#include <memory>
#include <utility>

namespace BackgroundNetwork {
namespace {

class NetworkWorker : public QObject {
public:
    void warmup()
    {
        ensureManager(false);
        ensureManager(true);
    }

    void cancel(quint64 reqId)
    {
        if (auto* reply = replies_.take(reqId)) {
            disconnect(reply, nullptr, this, nullptr);
            reply->abort();
            reply->deleteLater();
        }
    }

    void shutdownAll()
    {
        const auto active = replies_.values();
        replies_.clear();
        for (QNetworkReply* reply : active) {
            if (reply) {
                disconnect(reply, nullptr, this, nullptr);
                reply->abort();
                reply->deleteLater();
            }
        }
        defaultManager_.reset();
        noProxyManager_.reset();
    }

    void startRequest(quint64 reqId, bool isHead, const QUrl& url, const QByteArray& body,
                      const HeaderList& headers, int timeoutMs, bool noProxy, qint64 maxBytes,
                      ChunkCallback onChunk, ResponseCallback onFinished,
                      std::shared_ptr<QSet<quint64>> cancelledSet,
                      std::shared_ptr<QMutex> cancelledMutex)
    {
        auto isCancelled = [reqId, cancelledSet, cancelledMutex]() -> bool {
            QMutexLocker lock(cancelledMutex.get());
            return cancelledSet->contains(reqId);
        };
        if (isCancelled()) {
            return;
        }

        auto& nam = ensureManager(noProxy);
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        if (timeoutMs > 0) {
            request.setTransferTimeout(timeoutMs);
        }
        for (const auto& [name, value] : headers) {
            request.setRawHeader(name, value);
        }

        QNetworkReply* reply = isHead ? nam.head(request) : nam.post(request, body);
        replies_.insert(reqId, reply);

        struct State {
            QByteArray buffer;
            qint64 totalReceived = 0;
            bool oversized = false;
        };
        auto state = std::make_shared<State>();

        auto consume = [reply, maxBytes, onChunk, state, isCancelled]() {
            if (!reply->isOpen() || state->oversized || isCancelled()) {
                return;
            }
            const QByteArray bytes = reply->readAll();
            if (bytes.isEmpty()) {
                return;
            }
            state->totalReceived += bytes.size();
            if (maxBytes > 0 && state->totalReceived > maxBytes) {
                state->oversized = true;
                if (!reply->isFinished()) {
                    reply->abort();
                }
                return;
            }
            if (onChunk) {
                const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray contentType = reply->rawHeader("Content-Type");
                if (QCoreApplication* app = QCoreApplication::instance()) {
                    QMetaObject::invokeMethod(app, [onChunk, bytes, code, contentType, isCancelled]() {
                        if (!isCancelled()) {
                            onChunk(bytes, code, contentType);
                        }
                    }, Qt::QueuedConnection);
                }
            } else {
                state->buffer.append(bytes);
            }
        };

        connect(reply, &QNetworkReply::readyRead, this, consume);
        connect(reply, &QNetworkReply::finished, this,
                [this, reply, reqId, state, consume, onFinished, cancelledSet, cancelledMutex, isCancelled]() {
                    consume();
                    if (replies_.value(reqId) == reply) {
                        replies_.remove(reqId);
                    }
                    HttpResponse resp;
                    resp.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    resp.networkError = reply->error();
                    resp.errorString = reply->errorString();
                    resp.contentType = reply->rawHeader("Content-Type");
                    resp.redirectTarget = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
                    resp.body = std::move(state->buffer);
                    resp.oversized = state->oversized;
                    reply->deleteLater();

                    if (isCancelled()) {
                        QMutexLocker lock(cancelledMutex.get());
                        cancelledSet->remove(reqId);
                        return;
                    }
                    if (onFinished) {
                        if (QCoreApplication* app = QCoreApplication::instance()) {
                            QMetaObject::invokeMethod(app, [onFinished, resp = std::move(resp), reqId,
                                                            cancelledSet, cancelledMutex]() mutable {
                                bool cancelledNow = false;
                                {
                                    QMutexLocker lock(cancelledMutex.get());
                                    cancelledNow = cancelledSet->remove(reqId);
                                }
                                if (!cancelledNow) {
                                    onFinished(resp);
                                }
                            }, Qt::QueuedConnection);
                        }
                    }
                });
    }

private:
    QNetworkAccessManager& ensureManager(bool noProxy)
    {
        auto& target = noProxy ? noProxyManager_ : defaultManager_;
        if (!target) {
            target = std::make_unique<QNetworkAccessManager>();
            target->setProxy(noProxy ? QNetworkProxy::NoProxy : QNetworkProxy::DefaultProxy);
        }
        return *target;
    }

    std::unique_ptr<QNetworkAccessManager> defaultManager_;
    std::unique_ptr<QNetworkAccessManager> noProxyManager_;
    QHash<quint64, QNetworkReply*> replies_;
};

class NetworkRuntime {
public:
    static NetworkRuntime& instance()
    {
        static NetworkRuntime rt;
        return rt;
    }

    quint64 nextId()
    {
        return nextId_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    NetworkWorker* worker()
    {
        QMutexLocker lock(&mutex_);
        if (shuttingDown_) {
            return nullptr;
        }
        if (!thread_) {
            thread_ = new QThread;
            thread_->setObjectName(QStringLiteral("AuraPetBgNetwork"));
            worker_ = new NetworkWorker;
            worker_->moveToThread(thread_);
            QObject::connect(thread_, &QThread::finished, worker_, &QObject::deleteLater);
            thread_->start();
            if (QCoreApplication* app = QCoreApplication::instance()) {
                QObject::connect(app, &QCoreApplication::aboutToQuit, app, [this] {
                    shutdown();
                });
            }
        }
        return worker_;
    }

    void markCancelled(quint64 reqId)
    {
        {
            QMutexLocker lock(cancelledMutex_.get());
            cancelled_->insert(reqId);
        }
        if (auto* w = worker()) {
            QMetaObject::invokeMethod(w, [w, reqId] { w->cancel(reqId); }, Qt::QueuedConnection);
        }
    }

    std::shared_ptr<QSet<quint64>> cancelledSet() const { return cancelled_; }
    std::shared_ptr<QMutex> cancelledMutex() const { return cancelledMutex_; }

    void shutdown()
    {
        QThread* t = nullptr;
        NetworkWorker* w = nullptr;
        {
            QMutexLocker lock(&mutex_);
            if (shuttingDown_) {
                return;
            }
            shuttingDown_ = true;
            t = thread_;
            w = worker_;
            thread_ = nullptr;
            worker_ = nullptr;
        }
        if (t && w) {
            if (t->isRunning() && QThread::currentThread() != t) {
                QMetaObject::invokeMethod(w, [w] { w->shutdownAll(); }, Qt::BlockingQueuedConnection);
                t->quit();
                t->wait(1500);
            }
            delete t;
        }
    }

    ~NetworkRuntime()
    {
        shutdown();
    }

private:
    QMutex mutex_;
    QThread* thread_ = nullptr;
    NetworkWorker* worker_ = nullptr;
    bool shuttingDown_ = false;
    std::atomic<quint64> nextId_{0};
    std::shared_ptr<QSet<quint64>> cancelled_ = std::make_shared<QSet<quint64>>();
    std::shared_ptr<QMutex> cancelledMutex_ = std::make_shared<QMutex>();
};

} // namespace

void warmupAsync()
{
    auto& rt = NetworkRuntime::instance();
    if (auto* w = rt.worker()) {
        QMetaObject::invokeMethod(w, [w] { w->warmup(); }, Qt::QueuedConnection);
    }
}

quint64 head(const QUrl& url, const HeaderList& headers, int timeoutMs, bool noProxy,
             ResponseCallback onFinished)
{
    auto& rt = NetworkRuntime::instance();
    auto* w = rt.worker();
    if (!w) {
        return 0;
    }
    const quint64 id = rt.nextId();
    auto cancelled = rt.cancelledSet();
    auto cancelledMutex = rt.cancelledMutex();
    QMetaObject::invokeMethod(w, [w, id, url, headers, timeoutMs, noProxy,
                                  onFinished = std::move(onFinished),
                                  cancelled, cancelledMutex]() mutable {
        w->startRequest(id, true, url, {}, headers, timeoutMs, noProxy, 64 * 1024,
                        {}, std::move(onFinished), std::move(cancelled), std::move(cancelledMutex));
    }, Qt::QueuedConnection);
    return id;
}

quint64 post(const QUrl& url, const QByteArray& body, const HeaderList& headers,
             int timeoutMs, bool noProxy, qint64 maxBytes, ResponseCallback onFinished)
{
    auto& rt = NetworkRuntime::instance();
    auto* w = rt.worker();
    if (!w) {
        return 0;
    }
    const quint64 id = rt.nextId();
    auto cancelled = rt.cancelledSet();
    auto cancelledMutex = rt.cancelledMutex();
    QMetaObject::invokeMethod(w, [w, id, url, body, headers, timeoutMs, noProxy, maxBytes,
                                  onFinished = std::move(onFinished),
                                  cancelled, cancelledMutex]() mutable {
        w->startRequest(id, false, url, body, headers, timeoutMs, noProxy, maxBytes,
                        {}, std::move(onFinished), std::move(cancelled), std::move(cancelledMutex));
    }, Qt::QueuedConnection);
    return id;
}

quint64 postStream(const QUrl& url, const QByteArray& body, const HeaderList& headers,
                   int timeoutMs, bool noProxy, qint64 maxBytes,
                   ChunkCallback onChunk, ResponseCallback onFinished)
{
    auto& rt = NetworkRuntime::instance();
    auto* w = rt.worker();
    if (!w) {
        return 0;
    }
    const quint64 id = rt.nextId();
    auto cancelled = rt.cancelledSet();
    auto cancelledMutex = rt.cancelledMutex();
    QMetaObject::invokeMethod(w, [w, id, url, body, headers, timeoutMs, noProxy, maxBytes,
                                  onChunk = std::move(onChunk),
                                  onFinished = std::move(onFinished),
                                  cancelled, cancelledMutex]() mutable {
        w->startRequest(id, false, url, body, headers, timeoutMs, noProxy, maxBytes,
                        std::move(onChunk), std::move(onFinished),
                        std::move(cancelled), std::move(cancelledMutex));
    }, Qt::QueuedConnection);
    return id;
}

void cancel(quint64 requestId)
{
    if (requestId != 0) {
        NetworkRuntime::instance().markCancelled(requestId);
    }
}

} // namespace BackgroundNetwork
