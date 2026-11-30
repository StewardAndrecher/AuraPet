#include "app_diagnostics.h"
#include "settings_store.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <exception>
#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>
#endif

CircuitBreaker::CircuitBreaker(int failureThreshold, qint64 openDurationMs)
    : failureThreshold_(qMax(1, failureThreshold)), openDurationMs_(qMax<qint64>(500, openDurationMs))
{
}

bool CircuitBreaker::allowRequest(qint64 nowMs)
{
    if (!open_) {
        return true;
    }
    if (nowMs - openedAtMs_ >= openDurationMs_) {
        if (!halfOpenProbeInFlight_) {
            halfOpenProbeInFlight_ = true;
            return true;
        }
        return false;
    }
    return false;
}

void CircuitBreaker::recordSuccess()
{
    consecutiveFailures_ = 0;
    openedAtMs_ = 0;
    open_ = false;
    halfOpenProbeInFlight_ = false;
}

void CircuitBreaker::recordFailure(qint64 nowMs)
{
    ++consecutiveFailures_;
    if (halfOpenProbeInFlight_) {
        halfOpenProbeInFlight_ = false;
        open_ = true;
        openedAtMs_ = nowMs;
        return;
    }
    if (consecutiveFailures_ >= failureThreshold_) {
        open_ = true;
        openedAtMs_ = nowMs;
    }
}

void CircuitBreaker::reset()
{
    consecutiveFailures_ = 0;
    openedAtMs_ = 0;
    open_ = false;
    halfOpenProbeInFlight_ = false;
}

bool CircuitBreaker::isOpen(qint64 nowMs) const
{
    return open_ && (nowMs - openedAtMs_ < openDurationMs_);
}

qint64 CircuitBreaker::remainingCooldownMs(qint64 nowMs) const
{
    if (!isOpen(nowMs)) {
        return 0;
    }
    return qMax<qint64>(0, openDurationMs_ - (nowMs - openedAtMs_));
}

namespace AppDiagnostics {
namespace {
constexpr qint64 maxLogFileBytes = 2 * 1024 * 1024;
constexpr int maxLatencySamples = 256;

struct MetricBucket {
    qint64 total = 0;
    qint64 failed = 0;
    QVector<qint64> latencies;
    int writeCursor = 0;
};

QMutex& diagMutex()
{
    static QMutex m;
    return m;
}

QHash<QString, MetricBucket>& metricBuckets()
{
    static QHash<QString, MetricBucket> buckets;
    return buckets;
}

double percentile(QVector<qint64> sorted, double p)
{
    if (sorted.isEmpty()) {
        return 0.0;
    }
    std::sort(sorted.begin(), sorted.end());
    const double idx = qBound(0.0, p, 1.0) * (sorted.size() - 1);
    const int lo = static_cast<int>(std::floor(idx));
    const int hi = static_cast<int>(std::ceil(idx));
    if (lo == hi) {
        return static_cast<double>(sorted[lo]);
    }
    const double frac = idx - lo;
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

void appendJsonLine(const QByteArray& line)
{
    const QString path = logFilePath();
    if (path.isEmpty()) {
        return;
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (file.exists() && file.size() >= maxLogFileBytes) {
        const QString rotated = path + QStringLiteral(".1");
        QFile::remove(rotated);
        QFile::rename(path, rotated);
    }
    if (file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        file.write(line);
        file.write("\n", 1);
    }
}
} // namespace

QString newTraceId()
{
    return QUuid::createUuid().toString(QUuid::Id128).left(12);
}

QString errorCodeName(AuraErrorCode code)
{
    switch (code) {
    case AuraErrorCode::Ok:                  return QStringLiteral("OK");
    case AuraErrorCode::InvalidInput:        return QStringLiteral("E_INVALID_INPUT");
    case AuraErrorCode::MissingConfig:       return QStringLiteral("E_MISSING_CONFIG");
    case AuraErrorCode::Unauthorized:        return QStringLiteral("E_UNAUTHORIZED");
    case AuraErrorCode::Forbidden:           return QStringLiteral("E_FORBIDDEN");
    case AuraErrorCode::NotFound:            return QStringLiteral("E_NOT_FOUND");
    case AuraErrorCode::RateLimited:         return QStringLiteral("E_RATE_LIMITED");
    case AuraErrorCode::Timeout:             return QStringLiteral("E_TIMEOUT");
    case AuraErrorCode::NetworkOffline:      return QStringLiteral("E_NETWORK_OFFLINE");
    case AuraErrorCode::UpstreamUnavailable: return QStringLiteral("E_UPSTREAM_UNAVAILABLE");
    case AuraErrorCode::CircuitOpen:         return QStringLiteral("E_CIRCUIT_OPEN");
    case AuraErrorCode::ResponseOversized:   return QStringLiteral("E_RESPONSE_OVERSIZED");
    case AuraErrorCode::ParseFailed:         return QStringLiteral("E_PARSE_FAILED");
    case AuraErrorCode::DatabaseError:       return QStringLiteral("E_DATABASE");
    case AuraErrorCode::Cancelled:           return QStringLiteral("E_CANCELLED");
    case AuraErrorCode::Unknown:             return QStringLiteral("E_UNKNOWN");
    }
    return QStringLiteral("E_UNKNOWN");
}

QString redactSecrets(const QString& input)
{
    if (input.isEmpty()) {
        return input;
    }
    QString out = input;
    static const QRegularExpression bearerRe(QStringLiteral(R"((Bearer\s+)[A-Za-z0-9._\-+/=]{8,})"),
                                             QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression skRe(QStringLiteral(R"(\b(sk-[A-Za-z0-9_\-]{8,}))"));
    static const QRegularExpression keyParamRe(QStringLiteral(R"(((?:api[_-]?key|token|secret|authorization)\s*[:=]\s*["']?)[^\s"',;}{]{6,})"),
                                               QRegularExpression::CaseInsensitiveOption);
    out.replace(bearerRe, QStringLiteral(R"(\1***REDACTED***)"));
    out.replace(skRe, QStringLiteral("sk-***REDACTED***"));
    out.replace(keyParamRe, QStringLiteral(R"(\1***REDACTED***)"));
    return out;
}

AuraErrorInfo classifyHttpError(int httpStatus, QNetworkReply::NetworkError netError, const QString& rawDetail)
{
    const auto make = [](AuraErrorCode code, const QString& msg, bool retryable) {
        return AuraErrorInfo{code, errorCodeName(code), msg, retryable};
    };
    if (httpStatus == 401) {
        return make(AuraErrorCode::Unauthorized,
                    QStringLiteral("API Key 无效或已过期，请在「聊天记录 → AI 接口」重新检查并保存密钥。"), false);
    }
    if (httpStatus == 403) {
        return make(AuraErrorCode::Forbidden,
                    QStringLiteral("当前账号或密钥无权访问该模型，请检查权限或更换模型 ID。"), false);
    }
    if (httpStatus == 404) {
        return make(AuraErrorCode::NotFound,
                    QStringLiteral("接口地址或模型 ID 不存在，请检查「AI 接口」里的 Base URL 和模型名称。"), false);
    }
    if (httpStatus == 429) {
        return make(AuraErrorCode::RateLimited,
                    QStringLiteral("请求过于频繁或触发额度限流，请稍等几秒后再试。"), true);
    }
    if (httpStatus >= 500 && httpStatus < 600) {
        return make(AuraErrorCode::UpstreamUnavailable,
                    QStringLiteral("AI 服务暂时繁忙（HTTP %1），请稍后重试。").arg(httpStatus), true);
    }
    if (httpStatus >= 400 && httpStatus < 500) {
        const QString safe = redactSecrets(rawDetail).trimmed().left(140);
        return make(AuraErrorCode::InvalidInput,
                    safe.isEmpty()
                        ? QStringLiteral("请求参数被接口拒绝（HTTP %1），请检查模型配置。").arg(httpStatus)
                        : QStringLiteral("请求被接口拒绝（HTTP %1）：%2").arg(httpStatus).arg(safe),
                    false);
    }

    switch (netError) {
    case QNetworkReply::TimeoutError:
        return make(AuraErrorCode::Timeout,
                    QStringLiteral("等待 AI 响应超时，请检查网络连接或稍后重试。"), true);
    case QNetworkReply::HostNotFoundError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::ProxyConnectionRefusedError:
    case QNetworkReply::ProxyNotFoundError:
    case QNetworkReply::ProxyTimeoutError:
        return make(AuraErrorCode::NetworkOffline,
                    QStringLiteral("无法连接到 AI 服务，请检查网络、代理设置或服务地址是否正确。"), true);
    case QNetworkReply::ConnectionRefusedError:
        return make(AuraErrorCode::UpstreamUnavailable,
                    QStringLiteral("目标服务拒绝连接，若使用本机模型请先确认服务已启动。"), true);
    case QNetworkReply::RemoteHostClosedError:
        return make(AuraErrorCode::UpstreamUnavailable,
                    QStringLiteral("连接在回复完成前被服务端断开，请稍后重试。"), true);
    case QNetworkReply::SslHandshakeFailedError:
        return make(AuraErrorCode::NetworkOffline,
                    QStringLiteral("HTTPS 安全连接握手失败，请检查系统时间或网络代理证书。"), false);
    case QNetworkReply::OperationCanceledError:
        return make(AuraErrorCode::Cancelled,
                    QStringLiteral("请求已取消或超时，请稍后重试。"), true);
    default:
        break;
    }
    return make(AuraErrorCode::Unknown,
                QStringLiteral("连接 AI 服务时发生异常，请检查网络或接口配置后重试。"), false);
}

int retryBackoffDelayMs(int attemptIndex, int baseMs, int maxMs, double jitterRatio)
{
    const int clampedAttempt = qBound(0, attemptIndex, 8);
    const double expDelay = static_cast<double>(qMax(50, baseMs)) * std::pow(2.0, clampedAttempt);
    const double capped = qMin<double>(static_cast<double>(qMax(baseMs, maxMs)), expDelay);
    const double jr = qBound(0.0, jitterRatio, 0.5);
    const double jitter = (QRandomGenerator::global()->generateDouble() * 2.0 - 1.0) * jr * capped;
    return qMax(50, qRound(capped + jitter));
}

QString logFilePath()
{
    const QString root = SettingsStore::dataPath();
    if (root.isEmpty()) {
        return {};
    }
    return QDir(root).filePath(QStringLiteral("logs/aurapet.jsonl"));
}

void logEvent(const QString& level, const QString& component, const QString& event,
              const QString& traceId, AuraErrorCode code, qint64 latencyMs, const QString& detail)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("ts"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    obj.insert(QStringLiteral("level"), level);
    obj.insert(QStringLiteral("component"), component);
    obj.insert(QStringLiteral("event"), event);
    if (!traceId.isEmpty()) {
        obj.insert(QStringLiteral("traceId"), traceId);
    }
    obj.insert(QStringLiteral("code"), errorCodeName(code));
    if (latencyMs >= 0) {
        obj.insert(QStringLiteral("latencyMs"), latencyMs);
    }
    if (!detail.isEmpty()) {
        obj.insert(QStringLiteral("detail"), redactSecrets(detail).left(320));
    }
    const QByteArray line = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    QMutexLocker lock(&diagMutex());
    appendJsonLine(line);
}

void auditSecurity(const QString& action, const QString& target, bool ok, const QString& detail)
{
    logEvent(ok ? QStringLiteral("AUDIT") : QStringLiteral("WARN"),
             QStringLiteral("security"),
             action,
             {},
             ok ? AuraErrorCode::Ok : AuraErrorCode::Forbidden,
             -1,
             target + (detail.isEmpty() ? QString{} : QStringLiteral(" · ") + detail));
}

void recordMetric(const QString& domain, qint64 latencyMs, bool ok)
{
    QMutexLocker lock(&diagMutex());
    auto& b = metricBuckets()[domain];
    ++b.total;
    if (!ok) {
        ++b.failed;
    }
    if (latencyMs >= 0) {
        if (b.latencies.size() < maxLatencySamples) {
            b.latencies.append(latencyMs);
        } else {
            b.latencies[b.writeCursor] = latencyMs;
            b.writeCursor = (b.writeCursor + 1) % maxLatencySamples;
        }
    }
}

DomainMetrics metricsSnapshot(const QString& domain)
{
    QMutexLocker lock(&diagMutex());
    const auto it = metricBuckets().constFind(domain);
    if (it == metricBuckets().constEnd()) {
        return {};
    }
    const auto& b = it.value();
    DomainMetrics snap;
    snap.totalRequests = b.total;
    snap.failedRequests = b.failed;
    snap.errorRate = b.total > 0 ? static_cast<double>(b.failed) / static_cast<double>(b.total) : 0.0;
    snap.p50Ms = percentile(b.latencies, 0.50);
    snap.p95Ms = percentile(b.latencies, 0.95);
    return snap;
}

void resetMetricsForTesting()
{
    QMutexLocker lock(&diagMutex());
    metricBuckets().clear();
}

namespace {
char gCrashLogPath[1024] = {};

#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
void writeCrashStack(int sig) noexcept
{
    if (gCrashLogPath[0] != '\0') {
        const int fd = ::open(gCrashLogPath, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) {
            const char header[] = "AuraPet Fatal Crash Report\nSignal: ";
            (void)::write(fd, header, sizeof(header) - 1);
            char sigBuf[16] = {};
            const int n = std::snprintf(sigBuf, sizeof(sigBuf), "%d\n", sig);
            if (n > 0) {
                (void)::write(fd, sigBuf, static_cast<size_t>(n));
            }
            void* frames[64];
            const int count = ::backtrace(frames, 64);
            ::backtrace_symbols_fd(frames, count, fd);
            ::close(fd);
        }
    }
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}
#endif
} // namespace

void installCrashHandler()
{
    const QString root = SettingsStore::dataPath();
    if (root.isEmpty()) {
        return;
    }
    const QString logsDir = QDir(root).filePath(QStringLiteral("logs"));
    QDir().mkpath(logsDir);
    const QByteArray encoded = QFile::encodeName(QDir(logsDir).filePath(QStringLiteral("last-crash.log")));
    if (encoded.size() > 0 && static_cast<size_t>(encoded.size()) < sizeof(gCrashLogPath)) {
        std::memcpy(gCrashLogPath, encoded.constData(), static_cast<size_t>(encoded.size()) + 1);
    }
#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
    for (const int sig : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL}) {
        std::signal(sig, writeCrashStack);
    }
#endif
    std::set_terminate([] {
#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
        writeCrashStack(SIGABRT);
#else
        std::abort();
#endif
    });
}

QString consumePendingCrashReport()
{
    const QString root = SettingsStore::dataPath();
    if (root.isEmpty()) {
        return {};
    }
    const QDir logsDir(QDir(root).filePath(QStringLiteral("logs")));
    const QString pending = logsDir.filePath(QStringLiteral("last-crash.log"));
    if (!QFileInfo::exists(pending) || QFileInfo(pending).size() == 0) {
        return {};
    }
    const QString archived = logsDir.filePath(QStringLiteral("crash-%1.log").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))));
    if (QFile::rename(pending, archived)) {
        return archived;
    }
    return pending;
}
} // namespace AppDiagnostics
