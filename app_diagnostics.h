#pragma once

#include <QNetworkReply>
#include <QString>
#include <QVector>

#include <cstdint>

enum class AuraErrorCode {
    Ok = 0,
    InvalidInput,
    MissingConfig,
    Unauthorized,
    Forbidden,
    NotFound,
    RateLimited,
    Timeout,
    NetworkOffline,
    UpstreamUnavailable,
    CircuitOpen,
    ResponseOversized,
    ParseFailed,
    DatabaseError,
    Cancelled,
    Unknown,
};

struct AuraErrorInfo {
    AuraErrorCode code = AuraErrorCode::Unknown;
    QString codeText;
    QString userMessage;
    bool retryable = false;
};

struct DomainMetrics {
    qint64 totalRequests = 0;
    qint64 failedRequests = 0;
    double errorRate = 0.0;
    double p50Ms = 0.0;
    double p95Ms = 0.0;
};

class CircuitBreaker {
public:
    explicit CircuitBreaker(int failureThreshold = 4, qint64 openDurationMs = 20000);

    bool allowRequest(qint64 nowMs);
    void recordSuccess();
    void recordFailure(qint64 nowMs);
    void reset();

    bool isOpen(qint64 nowMs) const;
    qint64 remainingCooldownMs(qint64 nowMs) const;
    int consecutiveFailures() const { return consecutiveFailures_; }

private:
    int failureThreshold_ = 4;
    qint64 openDurationMs_ = 20000;
    int consecutiveFailures_ = 0;
    qint64 openedAtMs_ = 0;
    bool open_ = false;
    bool halfOpenProbeInFlight_ = false;
};

namespace AppDiagnostics {
QString newTraceId();
QString errorCodeName(AuraErrorCode code);
QString redactSecrets(const QString& input);

AuraErrorInfo classifyHttpError(int httpStatus, QNetworkReply::NetworkError netError,
                                const QString& rawDetail = {});

int retryBackoffDelayMs(int attemptIndex, int baseMs = 450, int maxMs = 4000, double jitterRatio = 0.25);

void logEvent(const QString& level, const QString& component, const QString& event,
              const QString& traceId = {}, AuraErrorCode code = AuraErrorCode::Ok,
              qint64 latencyMs = -1, const QString& detail = {});

void auditSecurity(const QString& action, const QString& target, bool ok, const QString& detail = {});

void recordMetric(const QString& domain, qint64 latencyMs, bool ok);
DomainMetrics metricsSnapshot(const QString& domain);
void resetMetricsForTesting();
QString logFilePath();

void installCrashHandler();
QString consumePendingCrashReport();
}
