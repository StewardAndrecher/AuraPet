#pragma once

#include <QtGlobal>

class QScreen;

// Hardware- and display-adaptive runtime budget for ultra-lightweight execution
// across low-RAM laptops and high-refresh / high-memory macOS & Windows desktops.
namespace RuntimeProfile {

// Total physical RAM in MiB (falls back safely to 8192 MiB if OS query unavailable).
qint64 systemMemoryMiB();

// Logical CPU count (always >= 1).
int logicalCpuCount();

// Adaptive per-pet display-resolution GIF frame cache budget in bytes.
// Scales cleanly from 32 MiB (<= 8 GB RAM) -> 64 MiB (8-16 GB) -> 96 MiB (> 16 GB).
// Can be overridden via AURAPET_GIF_CACHE_MB (clamped 16..256 MiB).
qint64 gifCacheBudgetBytes();

// Adaptive lookahead ring capacity for giant GIF streaming fallback (6..10 frames).
int gifStreamRingCapacity();

// Adaptive ceiling for full-cached frame count (300..600 frames).
int gifMaxFullCachedFrames();

// Adaptive background decode worker count (1 on <= 4-core machines, up to 2 on 8+ cores).
int animationDecodeThreads();

// Adaptive screen refresh rate in Hz (clamped 30..144 Hz, defaults to 60 Hz).
double effectiveRefreshHz(const QScreen* screen);

// Adaptive drag move pacing interval in ms: ~16ms on 60Hz displays, ~7-8ms on 120Hz/144Hz displays.
int dragStepIntervalMs(const QScreen* screen);

// Adaptive active roaming/physics tick interval in ms (capped at 120Hz to save battery on 240Hz monitors).
int motionFrameIntervalMs(const QScreen* screen);

} // namespace RuntimeProfile
