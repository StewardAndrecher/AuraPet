#pragma once

#include "app_diagnostics.h"

#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QUrl>

class QNetworkReply;
class QSettings;
class RoleLibrary;

namespace ChatSettings {
inline const QString baseUrlSetting = QStringLiteral("chat/baseUrl");
inline const QString modelSetting = QStringLiteral("chat/model");
inline const QString usesKeySetting = QStringLiteral("chat/usesKey");
inline const QString localKeySetting = QStringLiteral("chat/localKey");
inline const QString automaticSummarySetting = QStringLiteral("chat/automaticSummary");
inline const QString consentEndpointSetting = QStringLiteral("chat/acceptedEndpoint");
inline const QString privateChatSetting = QStringLiteral("chat/privateSession");
}

QUrl chatEndpoint(const QString& base);

class ChatSession : public QObject {
    Q_OBJECT

public:
    ChatSession(RoleLibrary& library, QSettings& settings);
    ~ChatSession() override;

    void setRole(const QString& roleId, bool reload = false);
    QString roleId() const { return roleId_; }
    QString roleName() const { return roleName_; }
    QString summaryStatus() const { return summaryStatus_; }
    bool busy() const { return preparing_ || active_ != nullptr || retryTimer_.isActive(); }
    bool proactiveReply() const { return proactiveReply_; }
    void resetResilienceForTesting();
    static bool flushPendingWrites(int timeoutMs = 5000);

    bool send(const QString& prompt, QString& error);
    bool speak();
    bool speakBanter(const QString& promptHint);
    void setProactiveEnabled(bool enabled);
    void setVoiceFirst(bool enabled) { voiceFirst_ = enabled; }
    void stop();
    bool clearHistory(QString& error);
    void organize(bool manual);

signals:
    void replyStarted();
    void replyUpdated(const QString& text);
    void replyFinished(const QString& text, const QString& error);
    void proactiveFailed();
    void historyChanged();
    void summaryStatusChanged(const QString& text);

private:
    bool request(const QString& prompt, bool proactive, QString& error);
    void startPreparedRequest(const QUrl& url, const QString& key, const QByteArray& payload,
                              const QString& prompt, bool proactive, bool privateSession,
                              const QString& traceId, int attempt);
    void finishReply(const QString& prompt, QString text, QString error, bool proactive, bool privateSession);
    void cancelRequests();
    void cancelRequest(QNetworkReply*& request);
    void setSummaryStatus(const QString& status);

    RoleLibrary& library_;
    QSettings& settings_;
    QNetworkAccessManager network_;
    QNetworkReply* active_ = nullptr;
    QNetworkReply* summaryReply_ = nullptr;
    QElapsedTimer summaryAttempt_;
    QTimer retryTimer_;
    CircuitBreaker breaker_{4, 20000};
    QString roleId_;
    QString roleName_;
    QString summaryStatus_;
    quint64 requestGen_ = 0;
    bool preparing_ = false;
    bool stopped_ = false;
    bool proactiveEnabled_ = true;
    bool proactiveReply_ = false;
    bool voiceFirst_ = false;
};
