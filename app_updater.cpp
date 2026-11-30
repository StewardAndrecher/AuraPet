#include "app_updater.h"
#include "app_diagnostics.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QUrl>

namespace AppUpdater {
namespace {
constexpr qint64 silentCheckCacheSeconds = 6 * 3600;
const QString lastCheckKey = QStringLiteral("updater/lastCheckUtc");
const QString lastTagKey = QStringLiteral("updater/lastTag");
const QString lastUrlKey = QStringLiteral("updater/lastUrl");

QVersionNumber parseVersionTag(QString tag)
{
    tag = tag.trimmed();
    if (tag.startsWith(u'v') || tag.startsWith(u'V')) {
        tag.remove(0, 1);
    }
    const qsizetype dash = tag.indexOf(u'-');
    if (dash > 0) {
        tag = tag.left(dash);
    }
    return QVersionNumber::fromString(tag);
}

QUrl releasesLatestWebUrl()
{
    QUrl url;
    url.setScheme(QStringLiteral("https"));
    url.setHost(QStringLiteral("github.com"));
    url.setPath(QStringLiteral("/StewardAndrecher/AuraPet/releases/latest"));
    return url;
}

void showUpdatePrompt(QWidget* parent, const QString& tag, const QString& current, const QUrl& targetUrl)
{
    QMessageBox box(parent);
    box.setWindowTitle(QStringLiteral("发现新版本"));
    box.setIcon(QMessageBox::Information);
    box.setText(QStringLiteral("发现 AuraPet 新版本 %1（当前 v%2）").arg(tag, current));
    box.setInformativeText(QStringLiteral("点击下方按钮前往 Releases 页面查看更新日志并下载最新版本。"));
    auto* downloadBtn = box.addButton(QStringLiteral("前往下载更新"), QMessageBox::AcceptRole);
    box.addButton(QStringLiteral("稍后再说"), QMessageBox::RejectRole);
    box.setDefaultButton(downloadBtn);
    box.exec();
    if (box.clickedButton() == downloadBtn) {
        QDesktopServices::openUrl(targetUrl.isValid() ? targetUrl : releasesLatestWebUrl());
    }
}
} // namespace

bool isNewerVersion(const QString& currentVersion, const QString& candidateTag)
{
    const QVersionNumber cur = parseVersionTag(currentVersion);
    const QVersionNumber cand = parseVersionTag(candidateTag);
    if (cur.isNull() || cand.isNull()) {
        return false;
    }
    return QVersionNumber::compare(cand, cur) > 0;
}

QString tagFromRedirectUrl(const QUrl& location)
{
    if (!location.isValid()) {
        return {};
    }
    const QString path = location.path();
    const QString marker = QStringLiteral("/releases/tag/");
    const qsizetype idx = path.indexOf(marker);
    if (idx < 0) {
        return {};
    }
    QString tag = path.mid(idx + marker.size()).trimmed();
    const qsizetype slash = tag.indexOf(u'/');
    if (slash > 0) {
        tag = tag.left(slash);
    }
    return tag;
}

void checkForUpdates(QWidget* parent, bool silentIfUpToDate)
{
    const QString current = QStringLiteral(AURAPET_VERSION);
    if (silentIfUpToDate) {
        QSettings settings;
        const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
        const qint64 lastSec = settings.value(lastCheckKey, 0).toLongLong();
        if (lastSec > 0 && (nowSec - lastSec) < silentCheckCacheSeconds) {
            const QString cachedTag = settings.value(lastTagKey).toString();
            const QUrl cachedUrl(settings.value(lastUrlKey).toString());
            if (!cachedTag.isEmpty() && isNewerVersion(current, cachedTag)) {
                showUpdatePrompt(parent, cachedTag, current, cachedUrl);
            }
            return;
        }
    }

    const QString traceId = AppDiagnostics::newTraceId();
    auto* manager = new QNetworkAccessManager(qApp);
    // Use HEAD on /releases/latest with ManualRedirectPolicy to parse the 302 Location tag,
    // avoiding GitHub anonymous REST API 60 req/hr 403 rate limits entirely.
    QNetworkRequest req(releasesLatestWebUrl());
    req.setRawHeader("User-Agent", QByteArray("AuraPet/") + QByteArray(AURAPET_VERSION));
    req.setRawHeader("X-Request-Id", traceId.toUtf8());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setTransferTimeout(6000);

    const QPointer<QWidget> anchor(parent);
    QNetworkReply* reply = manager->head(req);
    QObject::connect(reply, &QNetworkReply::finished, manager, [manager, reply, anchor, silentIfUpToDate, traceId, current] {
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto netErr = reply->error();
        const QUrl redirectTarget = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        const QUrl resolvedUrl = redirectTarget.isRelative()
            ? releasesLatestWebUrl().resolved(redirectTarget)
            : redirectTarget;
        reply->deleteLater();
        manager->deleteLater();

        const QUrl fallbackUrl = releasesLatestWebUrl();
        const QString tag = (code >= 300 && code < 400) ? tagFromRedirectUrl(resolvedUrl) : QString{};
        if (netErr != QNetworkReply::NoError || tag.isEmpty()) {
            AppDiagnostics::logEvent(QStringLiteral("WARN"), QStringLiteral("updater"), QStringLiteral("check_failed"),
                                     traceId, AppDiagnostics::classifyHttpError(code, netErr).code, -1,
                                     QStringLiteral("HTTP %1").arg(code));
            if (silentIfUpToDate) {
                return;
            }
            QMessageBox box(anchor.data());
            box.setWindowTitle(QStringLiteral("检查更新"));
            box.setIcon(QMessageBox::Information);
            box.setText(QStringLiteral("暂时无法获取最新版本信息"));
            box.setInformativeText(QStringLiteral("当前版本：v%1\n你可以稍后再试，或直接打开 Releases 页面查看。").arg(current));
            auto* openBtn = box.addButton(QStringLiteral("打开 Releases 页面"), QMessageBox::AcceptRole);
            box.addButton(QStringLiteral("关闭"), QMessageBox::RejectRole);
            box.exec();
            if (box.clickedButton() == openBtn) {
                QDesktopServices::openUrl(fallbackUrl);
            }
            return;
        }

        QSettings settings;
        settings.setValue(lastCheckKey, QDateTime::currentSecsSinceEpoch());
        settings.setValue(lastTagKey, tag);
        settings.setValue(lastUrlKey, resolvedUrl.toString());

        if (isNewerVersion(current, tag)) {
            AppDiagnostics::logEvent(QStringLiteral("INFO"), QStringLiteral("updater"), QStringLiteral("update_available"),
                                     traceId, AuraErrorCode::Ok, -1, tag);
            showUpdatePrompt(anchor.data(), tag, current, resolvedUrl);
        } else if (!silentIfUpToDate) {
            QMessageBox::information(anchor.data(), QStringLiteral("检查更新"),
                                     QStringLiteral("当前已是最新版本（v%1）。").arg(current));
        }
    });
}
} // namespace AppUpdater
