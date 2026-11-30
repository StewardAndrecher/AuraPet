#include "app_updater.h"
#include "app_diagnostics.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QPushButton>
#include <QUrl>

namespace AppUpdater {
namespace {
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

QUrl releasesApiUrl()
{
    QUrl url;
    url.setScheme(QStringLiteral("https"));
    url.setHost(QStringLiteral("api.github.com"));
    url.setPath(QStringLiteral("/repos/StewardAndrecher/AuraPet/releases/latest"));
    return url;
}

QUrl releasesWebUrl()
{
    QUrl url;
    url.setScheme(QStringLiteral("https"));
    url.setHost(QStringLiteral("github.com"));
    url.setPath(QStringLiteral("/StewardAndrecher/AuraPet/releases/latest"));
    return url;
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

void checkForUpdates(QWidget* parent, bool silentIfUpToDate)
{
    const QString traceId = AppDiagnostics::newTraceId();
    auto* manager = new QNetworkAccessManager(qApp);
    QNetworkRequest req(releasesApiUrl());
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("User-Agent", QByteArray("AuraPet/") + QByteArray(AURAPET_VERSION));
    req.setRawHeader("X-Request-Id", traceId.toUtf8());
    req.setTransferTimeout(8000);

    const QPointer<QWidget> anchor(parent);
    QNetworkReply* reply = manager->get(req);
    QObject::connect(reply, &QNetworkReply::finished, manager, [manager, reply, anchor, silentIfUpToDate, traceId] {
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto netErr = reply->error();
        const QByteArray payload = reply->readAll();
        reply->deleteLater();
        manager->deleteLater();

        const QUrl fallbackUrl = releasesWebUrl();
        if (netErr != QNetworkReply::NoError || code < 200 || code >= 300) {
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
            box.setInformativeText(QStringLiteral("当前版本：v%1\n你可以稍后再试，或直接打开 Releases 页面查看。")
                                       .arg(QStringLiteral(AURAPET_VERSION)));
            auto* openBtn = box.addButton(QStringLiteral("打开 Releases 页面"), QMessageBox::AcceptRole);
            box.addButton(QStringLiteral("关闭"), QMessageBox::RejectRole);
            box.exec();
            if (box.clickedButton() == openBtn) {
                QDesktopServices::openUrl(fallbackUrl);
            }
            return;
        }

        const QJsonObject obj = QJsonDocument::fromJson(payload).object();
        const QString tag = obj.value(QStringLiteral("tag_name")).toString().trimmed();
        const QString htmlUrl = obj.value(QStringLiteral("html_url")).toString().trimmed();
        const QString notes = obj.value(QStringLiteral("body")).toString().trimmed().left(420);
        const QString current = QStringLiteral(AURAPET_VERSION);

        if (isNewerVersion(current, tag)) {
            AppDiagnostics::logEvent(QStringLiteral("INFO"), QStringLiteral("updater"), QStringLiteral("update_available"),
                                     traceId, AuraErrorCode::Ok, -1, tag);
            QMessageBox box(anchor.data());
            box.setWindowTitle(QStringLiteral("发现新版本"));
            box.setIcon(QMessageBox::Information);
            box.setText(QStringLiteral("发现 AuraPet 新版本 %1（当前 v%2）").arg(tag, current));
            box.setInformativeText(notes.isEmpty()
                                       ? QStringLiteral("点击下方按钮前往 Releases 页面下载最新版本。")
                                       : notes);
            auto* downloadBtn = box.addButton(QStringLiteral("前往下载更新"), QMessageBox::AcceptRole);
            box.addButton(QStringLiteral("稍后再说"), QMessageBox::RejectRole);
            box.setDefaultButton(downloadBtn);
            box.exec();
            if (box.clickedButton() == downloadBtn) {
                const QUrl target = QUrl(htmlUrl).isValid() ? QUrl(htmlUrl) : fallbackUrl;
                QDesktopServices::openUrl(target);
            }
        } else if (!silentIfUpToDate) {
            QMessageBox::information(anchor.data(), QStringLiteral("检查更新"),
                                     QStringLiteral("当前已是最新版本（v%1）。").arg(current));
        }
    });
}
} // namespace AppUpdater
