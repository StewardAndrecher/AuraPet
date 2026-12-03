#pragma once

#include <QByteArray>
#include <QList>
#include <QNetworkReply>
#include <QPair>
#include <QString>
#include <QUrl>

#include <functional>

namespace BackgroundNetwork {

struct HttpResponse {
    int statusCode = 0;
    QNetworkReply::NetworkError networkError = QNetworkReply::NoError;
    QString errorString;
    QByteArray contentType;
    QUrl redirectTarget;
    QByteArray body;
    bool oversized = false;
};

using HeaderList = QList<QPair<QByteArray, QByteArray>>;
using ResponseCallback = std::function<void(const HttpResponse&)>;
using ChunkCallback = std::function<void(const QByteArray& chunk, int statusCode, const QByteArray& contentType)>;

// Warm up the background network thread asynchronously without touching the UI thread.
void warmupAsync();

// All requests execute QNetworkAccessManager, OS proxy lookup, DNS, and TLS entirely
// on a dedicated background thread; callbacks are always delivered on the main thread.
quint64 head(const QUrl& url, const HeaderList& headers, int timeoutMs, bool noProxy,
             ResponseCallback onFinished);

quint64 post(const QUrl& url, const QByteArray& body, const HeaderList& headers,
             int timeoutMs, bool noProxy, qint64 maxBytes, ResponseCallback onFinished);

quint64 postStream(const QUrl& url, const QByteArray& body, const HeaderList& headers,
                   int timeoutMs, bool noProxy, qint64 maxBytes,
                   ChunkCallback onChunk, ResponseCallback onFinished);

void cancel(quint64 requestId);

} // namespace BackgroundNetwork
