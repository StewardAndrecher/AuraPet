#include "pet_focus_chat_controller.h"
#include "desktop_pet_manager.h"
#include "focus_session.h"
#include "mac_companion_services.h"
#include "pet_instance.h"
#include "role_library.h"
#include "role_package.h"
#include "settings_store.h"
#include "voice_backends.h"
#include "voice_training.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRandomGenerator>
#include <QScreen>
#include <QUrl>

#include <algorithm>

namespace {
const auto reminderKey = QStringLiteral("focus/systemNotifications");
} // namespace

PetFocusChatController::PetFocusChatController(DesktopPetManager& manager)
    : manager_(manager)
{
    wireFocusAndTrainingSignals();

    reminderTimer_.setInterval(5000);
    connect(&reminderTimer_, &QTimer::timeout, this, &PetFocusChatController::checkReminders);
    reminderTimer_.start();

    flockTimer_.setInterval(450);
    connect(&flockTimer_, &QTimer::timeout, this, &PetFocusChatController::tickFlockCoordinator);
    flockTimer_.start();

    QTimer::singleShot(1500, this, &PetFocusChatController::syncQwenVoicePoolConfig);
}

void PetFocusChatController::stopTimers()
{
    reminderTimer_.stop();
    flockTimer_.stop();
}

void PetFocusChatController::wireFocusAndTrainingSignals()
{
    connect(&manager_.voiceTraining(), &VoiceTraining::trainingFinished, this,
        [this](bool ok, const QString& roleId, TrainingBackendId backend, const QString& jobFolder) {
            if (!ok || roleId.isEmpty() || !manager_.library().available()) {
                return;
            }
            if (backend == TrainingBackendId::GptSovitsV2Pro && !jobFolder.isEmpty()) {
                QFile resFile(QDir(jobFolder).filePath(QStringLiteral("gptsovits_result.json")));
                if (resFile.open(QIODevice::ReadOnly)) {
                    const auto doc = QJsonDocument::fromJson(resFile.readAll()).object();
                    const auto refs = doc.value(QStringLiteral("refs")).toObject();
                    const auto weights = doc.value(QStringLiteral("weights")).toObject();
                    for (auto it = refs.constBegin(); it != refs.constEnd(); ++it) {
                        const QString lang = it.key();
                        const auto refObj = it.value().toObject();
                        auto cfg = loadGptSovitsRoleConfig(manager_.stored().native(), roleId, lang);
                        const QString refAudio = refObj.value(QStringLiteral("ref_audio")).toString().trimmed();
                        const QString promptText = refObj.value(QStringLiteral("prompt_text")).toString().trimmed();
                        if (!refAudio.isEmpty()) cfg.refAudioPath = refAudio;
                        if (!promptText.isEmpty()) cfg.promptText = promptText;
                        cfg.promptLang = lang;
                        const auto wObj = weights.value(lang).toObject();
                        const QString gptW = wObj.value(QStringLiteral("gpt")).toString().trimmed();
                        const QString sovitsW = wObj.value(QStringLiteral("sovits")).toString().trimmed();
                        if (!gptW.isEmpty()) cfg.gptWeightsPath = gptW;
                        if (!sovitsW.isEmpty()) cfg.sovitsWeightsPath = sovitsW;
                        saveGptSovitsRoleConfig(manager_.stored().native(), roleId, lang, cfg);
                    }
                    manager_.stored().native().sync();
                }
            }
            QString err;
            auto share = manager_.library().shareFor(roleId, err, true);
            if (err.isEmpty() && ensureRoleReferenceVoices(share)) {
                manager_.library().saveShare(roleId, share, err);
            }
            manager_.refreshRole(roleId, false);
        });

    connect(&manager_.focus(), &FocusSession::changed, this, [this] {
        for (const auto& pet : manager_.pets()) {
            pet->syncQuietMode();
        }
    });
    connect(&manager_.focus(), &FocusSession::focusStarted, this, [this] {
        if (manager_.focus().doNotDisturb()) {
            return;
        }
        for (const auto& pet : manager_.pets()) {
            if (pet->window().isVisible()) {
                QString err;
                const auto events = manager_.library().shareFor(pet->roleId(), err, false)
                                        .behavior.value(QStringLiteral("events")).toObject();
                pet->runBinding(events.value(eventKey(CompanionEvent::FocusStarted)).toObject(), true);
            }
        }
    });
    connect(&manager_.focus(), &FocusSession::breakStarted, this, [this] {
        if (manager_.focus().doNotDisturb()) {
            return;
        }
        for (const auto& pet : manager_.pets()) {
            if (pet->window().isVisible()) {
                pet->runEvent(CompanionEvent::BreakStarted);
            }
        }
    });
    connect(&manager_.focus(), &FocusSession::breakCompleted, this, [this] {
        if (!manager_.focus().doNotDisturb() && manager_.stored().native().value(reminderKey, false).toBool()) {
            sendCompanionReminder(QStringLiteral("休息结束，可以开始下一轮专注。"));
        }
        if (manager_.focus().doNotDisturb()) {
            return;
        }
        bool announced = false;
        for (const auto& pet : manager_.pets()) {
            if (pet->window().isVisible()) {
                if (!announced) {
                    pet->announceBanner(QStringLiteral("休息结束 · 可以开始下一轮专注"));
                    announced = true;
                }
                pet->runEvent(CompanionEvent::BreakFinished);
            }
        }
    });
    connect(&manager_.focus(), &FocusSession::completed, this, [this] {
        if (!manager_.focus().doNotDisturb() && manager_.stored().native().value(reminderKey, false).toBool()) {
            sendCompanionReminder(
                QStringLiteral("专注结束，建议休息 %1 分钟。").arg(manager_.focus().recommendedBreakMinutes()));
        }
        if (manager_.focus().doNotDisturb()) {
            return;
        }
        bool firstVisible = true;
        for (const auto& pet : manager_.pets()) {
            if (pet->window().isVisible()) {
                pet->handleFocusCompleted(firstVisible, firstVisible);
                firstVisible = false;
            }
        }
    });
}

void PetFocusChatController::syncQwenVoicePoolConfig()
{
    QUrl endpoint(manager_.stored().native().value(QStringLiteral("speech/endpoint")).toString().trimmed());
    if (!endpoint.isValid() || endpoint.host().isEmpty()) {
        endpoint.setScheme(QStringLiteral("http"));
        endpoint.setHost(QStringLiteral("127.0.0.1"));
        endpoint.setPort(17860);
    }
    const QString host = endpoint.host().toLower();
    if (host != QStringLiteral("127.0.0.1") && host != QStringLiteral("localhost")) {
        return;
    }
    endpoint.setPath(QStringLiteral("/v1/config"));
    endpoint.setQuery({});

    auto* nam = new QNetworkAccessManager(this);
    nam->setProxy(QNetworkProxy::NoProxy);
    QNetworkRequest request(endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setTransferTimeout(2000);

    QJsonObject payload;
    payload.insert(QStringLiteral("max_workers"), manager_.qwenMaxWorkers());
    payload.insert(QStringLiteral("idle_unload_sec"), manager_.qwenIdleUnloadEnabled() ? 600.0 : 0.0);

    QNetworkReply* reply = nam->post(request, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, nam, [nam, reply] {
        reply->deleteLater();
        nam->deleteLater();
    });
}

void PetFocusChatController::onUserChatStarted(const QString& activeRoleId)
{
    const auto& pets = manager_.pets();
    if (pets.size() < 2) {
        return;
    }
    const int cap = manager_.qwenMaxWorkers();
    for (const auto& pet : pets) {
        if (pet->roleId() == activeRoleId) {
            continue;
        }
        if (cap <= 1 || pet->isVoiceBusy()) {
            pet->dismissBackgroundSpeech();
        }
    }
}

void PetFocusChatController::publishSocialAd(AdKind kind, const QString& sourceRoleId, const QPointF& center,
                                             double radius, int maxSlots, qint64 ttlMs, const QString& payload)
{
    if (manager_.pets().size() < 2 || !manager_.multiPetFlockEnabled() || manager_.focus().quiet()) {
        return;
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    BehaviorAd ad;
    ad.id = QStringLiteral("%1:%2:%3").arg(static_cast<int>(kind)).arg(sourceRoleId).arg(nowMs / 1000);
    ad.kind = kind;
    ad.sourceRoleId = sourceRoleId;
    ad.position = center;
    ad.radius = radius;
    ad.maxSlots = maxSlots;
    ad.expiresAtMs = nowMs + ttlMs;
    ad.payload = payload;
    manager_.blackboard().publishAd(ad);
}

void PetFocusChatController::checkReminders()
{
    const auto& pets = manager_.pets();
    if (pets.empty()) {
        return;
    }
    const QDateTime now = QDateTime::currentDateTime();
    const ForegroundContext fg = manager_.currentForegroundContext();
    bool voiceBusy = false;
    for (const auto& pet : pets) {
        pet->syncCompanionRhythm(fg, now);
        pet->saveState(false);
        voiceBusy = voiceBusy || pet->isVoiceBusy();
    }
    const int count = static_cast<int>(pets.size());
    for (int offset = 0; offset < count; ++offset) {
        const int idx = (reminderCursor_ + offset) % count;
        if (pets[static_cast<size_t>(idx)]->pollReminder(now, voiceBusy)) {
            reminderCursor_ = (idx + 1) % count;
            return;
        }
    }
    reminderCursor_ = (reminderCursor_ + 1) % count;
}

void PetFocusChatController::tickFlockCoordinator()
{
    const auto& pets = manager_.pets();
    if (manager_.isDesktopHidden() || pets.size() < 2 || manager_.formationMode() != FormationMode::None) {
        return;
    }
    if (!manager_.multiPetFlockEnabled()) {
        return;
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    auto& blackboard = manager_.blackboard();
    blackboard.pruneExpired(nowMs);

    QList<QRectF> exclusions;
    QString speaker;
    for (const auto& pet : pets) {
        blackboard.upsertSlot(pet->buildSlotRecord());
        exclusions.append(pet->activeExclusionRects());
        if (speaker.isEmpty() && pet->isBusyOrSpeaking()) {
            speaker = pet->roleId();
        }
        if (pet->isResting() && pet->activityPercent() < 48.0 && pet->effectiveRhythm() != EffectiveRhythm::Focus) {
            BehaviorAd napAd;
            napAd.id = QStringLiteral("nap:%1").arg(pet->roleId());
            napAd.kind = AdKind::PetNap;
            napAd.sourceRoleId = pet->roleId();
            napAd.position = QPointF(pet->window().frameGeometry().center());
            napAd.radius = 280.0;
            napAd.maxSlots = 1;
            napAd.expiresAtMs = nowMs + 9000;
            blackboard.publishAd(napAd);
        }
    }
    blackboard.setExclusionRects(exclusions);
    blackboard.setActiveSpeaker(speaker);

    if (manager_.focus().quiet() || QApplication::activeModalWidget() || QApplication::activePopupWidget()) {
        return;
    }

    auto& rng = *QRandomGenerator::global();

    const auto passBys = blackboard.detectPassByPairs(nowMs, 28000);
    for (const auto& pair : passBys) {
        auto* a = manager_.findPet(pair.firstRoleId);
        auto* b = manager_.findPet(pair.secondRoleId);
        if (!a || !b) {
            continue;
        }
        a->reactToPassBy(b->personality());
        b->reactToPassBy(a->personality());
        if (speaker.isEmpty() && nowMs - lastMicroBubbleMs_ >= 90000 && rng.generateDouble() < 0.35) {
            lastMicroBubbleMs_ = nowMs;
            const QString lineA = a->personality() == PetPersonalityPreset::Calm
                ? QStringLiteral("（微微颔首）")
                : (a->personality() == PetPersonalityPreset::Lively
                    ? QStringLiteral("（顺路蹭了蹭）")
                    : QStringLiteral("（打了个照面）"));
            const QString lineB = b->personality() == PetPersonalityPreset::Calm
                ? QStringLiteral("（轻轻点头回应）")
                : QStringLiteral("（歪头笑了笑）");
            a->saySocialMicroLine(lineA);
            const QPointer<PetInstance> guardedB(b);
            QTimer::singleShot(1350, this, [this, guardedB, lineB] {
                if (guardedB && !manager_.focus().quiet() && manager_.blackboard().activeSpeaker().isEmpty()) {
                    guardedB->saySocialMicroLine(lineB);
                }
            });
        }
    }

    const qint64 leaderIntervalMs = qMax(8000LL, static_cast<qint64>(manager_.behaviorTuning().flockLeaderIntervalSec) * 1000LL);
    if (blackboard.currentLeader(nowMs).isEmpty() && nowMs - lastLeaderAttemptMs_ >= leaderIntervalMs) {
        lastLeaderAttemptMs_ = nowMs;
        PetInstance* bestLeader = nullptr;
        double bestScore = 0.35;
        for (const auto& pet : pets) {
            if (!pet->window().isVisible() || !pet->roaming() || pet->isBusyOrSpeaking()
                || pet->effectiveRhythm() == EffectiveRhythm::Focus) {
                continue;
            }
            const auto traits = personalityTraits(pet->personality());
            const double score = traits.initiative * (0.4 + 0.6 * (pet->activityPercent() / 100.0))
                               + rng.generateDouble() * 0.25;
            if (score > bestScore) {
                bestScore = score;
                bestLeader = pet.get();
            }
        }
        if (bestLeader && rng.generateDouble() < 0.45) {
            if (const auto* screen = bestLeader->window().screen()) {
                const QRect work = screen->availableGeometry();
                const QRectF bounds(work.topLeft(), (work.size() - bestLeader->window().size()).expandedTo(QSize(0, 0)));
                const double selfR = personalityTraits(bestLeader->personality()).personalSpacePx;
                const QPointF destTopLeft = DesktopSpatialPlanner::sampleInfluenceSlot(
                    bounds, QSizeF(bestLeader->window().size()), blackboard.slotsMap(),
                    blackboard.exclusionRects(), bestLeader->roleId(), selfR, rng);
                const QPointF destCenter = destTopLeft + QPointF(bestLeader->window().width() / 2.0,
                                                                 bestLeader->window().height() / 2.0);
                if (blackboard.tryClaimLeader(bestLeader->roleId(), destCenter, nowMs, 10000)) {
                    bestLeader->moveToFlockTarget(destTopLeft);
                    BehaviorAd migrateAd;
                    migrateAd.id = QStringLiteral("migrate:%1:%2").arg(bestLeader->roleId()).arg(nowMs / 1000);
                    migrateAd.kind = AdKind::LeaderMigrate;
                    migrateAd.sourceRoleId = bestLeader->roleId();
                    migrateAd.position = destCenter;
                    migrateAd.radius = 900.0;
                    migrateAd.maxSlots = qMax(1, static_cast<int>(pets.size()) - 1);
                    migrateAd.expiresAtMs = nowMs + 8500;
                    blackboard.publishAd(migrateAd);
                }
            }
        }
    }

    for (const auto& pet : pets) {
        if (!pet->window().isVisible() || !pet->roaming() || pet->isBusyOrSpeaking() || pet->isDirectedMoving()
            || pet->effectiveRhythm() == EffectiveRhythm::Focus) {
            continue;
        }
        const auto claimed = blackboard.claimBestAd(pet->roleId(), nowMs, rng);
        if (!claimed) {
            continue;
        }
        const auto traits = personalityTraits(pet->personality());
        if (claimed->kind == AdKind::UserChat && pet->personality() == PetPersonalityPreset::Calm) {
            pet->window().playListenAck();
            continue;
        }
        if (const auto* screen = pet->window().screen()) {
            const QRect work = screen->availableGeometry();
            const QRectF bounds(work.topLeft(), (work.size() - pet->window().size()).expandedTo(QSize(0, 0)));
            const double prefDist = qMax(traits.personalSpacePx, 95.0);
            const QPointF slotTopLeft = DesktopSpatialPlanner::sampleCompanionSlot(
                bounds, QSizeF(pet->window().size()), claimed->position, prefDist,
                blackboard.slotsMap(), blackboard.exclusionRects(), pet->roleId(), traits.personalSpacePx, rng);
            pet->moveToFlockTarget(slotTopLeft);
        }
    }

    maybeTriggerAiBanter(nowMs);
}

void PetFocusChatController::maybeTriggerAiBanter(qint64 nowMs)
{
    const auto& pets = manager_.pets();
    if (!manager_.multiPetAiBanterEnabled() || aiBanterInProgress_ || pets.size() < 2
        || !manager_.blackboard().activeSpeaker().isEmpty() || manager_.focus().quiet()) {
        return;
    }
    const qint64 banterCooldownMs = qMax(3LL, static_cast<qint64>(manager_.behaviorTuning().multiPetBanterCooldownMin)) * 60LL * 1000LL;
    if (lastAiBanterMs_ != 0 && nowMs - lastAiBanterMs_ < banterCooldownMs) {
        return;
    }
    QList<PetInstance*> eligible;
    for (const auto& pet : pets) {
        if (pet->window().isVisible() && !pet->isBusyOrSpeaking()
            && pet->effectiveRhythm() != EffectiveRhythm::Focus && pet->activityPercent() >= 45.0) {
            eligible.append(pet.get());
        }
    }
    if (eligible.size() < 2) {
        return;
    }
    auto& rng = *QRandomGenerator::global();
    if (rng.generateDouble() > 0.002) {
        return;
    }
    std::sort(eligible.begin(), eligible.end(), [](PetInstance* a, PetInstance* b) {
        return personalityTraits(a->personality()).initiative > personalityTraits(b->personality()).initiative;
    });
    PetInstance* initiator = eligible.at(0);
    PetInstance* responder = eligible.at(1 + rng.bounded(eligible.size() - 1));
    if (!initiator || !responder || initiator == responder) {
        return;
    }
    const QString promptA = QStringLiteral(
        "同屏的另一位桌面伙伴「%1」就在你旁边。请完全以你的角色口吻，自然地对「%1」随口搭一句话（例如打招呼、评价当下氛围或轻声提醒），"
        "不超过 28 个字，仅输出一句角色会说的话。").arg(responder->roleName());

    aiBanterInProgress_ = true;
    lastAiBanterMs_ = nowMs;
    const QPointer<PetInstance> guardedResponder(responder);
    const QString initiatorName = initiator->roleName();
    const bool started = initiator->startAiBanter(promptA, [this, guardedResponder, initiatorName](const QString& lineA) {
        if (!guardedResponder || lineA.trimmed().isEmpty() || manager_.focus().quiet()) {
            aiBanterInProgress_ = false;
            return;
        }
        QTimer::singleShot(2600, this, [this, guardedResponder, initiatorName, lineA] {
            if (!guardedResponder || manager_.focus().quiet() || guardedResponder->isBusyOrSpeaking()) {
                aiBanterInProgress_ = false;
                return;
            }
            const QString promptB = QStringLiteral(
                "同屏的桌面伙伴「%1」刚刚对你说了：「%2」。请完全以你的角色口吻简短回应一句，不超过 28 个字，仅输出一句角色会说的话。")
                .arg(initiatorName, lineA.left(120));
            if (!guardedResponder->startAiBanter(promptB, [this](const QString&) {
                    aiBanterInProgress_ = false;
                })) {
                aiBanterInProgress_ = false;
            }
        });
    });
    if (!started) {
        aiBanterInProgress_ = false;
    }
}
