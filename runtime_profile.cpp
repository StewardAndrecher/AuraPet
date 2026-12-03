#include "runtime_profile.h"

#include <QByteArray>
#include <QGuiApplication>
#include <QScreen>
#include <QThread>

#include <cmath>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(Q_OS_MACOS)
#include <sys/sysctl.h>
#include <sys/types.h>
#endif

namespace RuntimeProfile {
namespace {
qint64 queryPhysicalMemoryMiB()
{
#ifdef Q_OS_WIN
    MEMORYSTATUSEX st{};
    st.dwLength = sizeof(st);
    if (GlobalMemoryStatusEx(&st) && st.ullTotalPhys > 0) {
        return static_cast<qint64>(st.ullTotalPhys / (1024ULL * 1024ULL));
    }
#elif defined(Q_OS_MACOS)
    uint64_t memBytes = 0;
    size_t len = sizeof(memBytes);
    if (sysctlbyname("hw.memsize", &memBytes, &len, nullptr, 0) == 0 && memBytes > 0) {
        return static_cast<qint64>(memBytes / (1024ULL * 1024ULL));
    }
#endif
    return 8192;
}
} // namespace

qint64 systemMemoryMiB()
{
    static const qint64 cached = queryPhysicalMemoryMiB();
    return cached;
}

int logicalCpuCount()
{
    static const int cached = qMax(1, QThread::idealThreadCount());
    return cached;
}

qint64 gifCacheBudgetBytes()
{
    const QByteArray overrideMb = qgetenv("AURAPET_GIF_CACHE_MB").trimmed();
    if (!overrideMb.isEmpty()) {
        bool ok = false;
        const int parsed = overrideMb.toInt(&ok);
        if (ok && parsed > 0) {
            return qint64(qBound(16, parsed, 256)) * 1024LL * 1024LL;
        }
    }
    const qint64 ramMiB = systemMemoryMiB();
    if (ramMiB <= 8192 + 512) {
        return 32LL * 1024LL * 1024LL;
    }
    if (ramMiB <= 16384 + 512) {
        return 64LL * 1024LL * 1024LL;
    }
    return 96LL * 1024LL * 1024LL;
}

int gifStreamRingCapacity()
{
    const qint64 ramMiB = systemMemoryMiB();
    if (ramMiB <= 8192 + 512) {
        return 6;
    }
    if (ramMiB <= 16384 + 512) {
        return 8;
    }
    return 10;
}

int gifMaxFullCachedFrames()
{
    const qint64 ramMiB = systemMemoryMiB();
    if (ramMiB <= 8192 + 512) {
        return 300;
    }
    if (ramMiB <= 16384 + 512) {
        return 450;
    }
    return 600;
}

int animationDecodeThreads()
{
    const int cpus = logicalCpuCount();
    return (cpus <= 4) ? 1 : qBound(1, cpus / 4, 2);
}

double effectiveRefreshHz(const QScreen* screen)
{
    const QScreen* target = screen ? screen : QGuiApplication::primaryScreen();
    if (!target) {
        return 60.0;
    }
    const qreal raw = target->refreshRate();
    if (raw < 24.0 || raw > 480.0 || !std::isfinite(raw)) {
        return 60.0;
    }
    return qBound(30.0, static_cast<double>(raw), 144.0);
}

int dragStepIntervalMs(const QScreen* screen)
{
    const double hz = qBound(60.0, effectiveRefreshHz(screen), 144.0);
    return qBound(6, static_cast<int>(std::floor(1000.0 / hz)), 16);
}

int motionFrameIntervalMs(const QScreen* screen)
{
    const double hz = qBound(30.0, effectiveRefreshHz(screen), 120.0);
    return qBound(8, static_cast<int>(std::round(1000.0 / hz)), 33);
}

} // namespace RuntimeProfile
