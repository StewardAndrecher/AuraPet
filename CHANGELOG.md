# Changelog

All notable changes to AuraPet are documented in this file.

## [1.0.35] - 2026-11-30

### Fixed
- **退出流程与对象生命周期**：`DesktopPetManager` 成员声明顺序调整为 `PetBlackboard` / `MacWindowLayerCoordinator` 先于 `pets_`，修复 `PetInstance` 析构回调 `removeSlot()` / `unregisterPet()` 时的 use-after-free（历史 `EXC_BAD_ACCESS` 崩溃根因）。
- **文档路径纠正**：将 API Key 与本地数据目录说明统一为实际路径 `~/Library/Application Support/Gif-Pet/Gif-Pet/`（Windows 为 `%LOCALAPPDATA%\Gif-Pet\Gif-Pet\`）。
- **编译告警清理**：移除未使用的 `smoothing` 常量、补全 `ActionAsset::recipe` 聚合初始化、消除 `[=, this]` C++20 扩展写法，保证 MSVC / AppleClang 在 C++17 下零告警。
- **CI 运行器迁移**：GitHub 已于 2026-11-02 退役 `macos-14` 镜像，发布工作流改用 `macos-15`，避免 macOS 任务在分配机器前被直接取消。
- **系统要求校正**：发行包依赖 Homebrew `macos-15` 预编译库，最低系统要求统一改为 macOS 15.0+（Apple Silicon），避免在 macOS 14 上因 dyld 版本不匹配无法启动。
- **Windows 构建修复**：`speech_audio_win.cpp` 的 `qBound` 显式统一为 `qint64`；`role_package.cpp` / `voice_training.cpp` 的 `QString::arg` 改为 `QString::number` + `rightJustified`；`random_speech.cpp` 的 `QJsonObject` 迭代改用 `begin/end`，修复 MSVC + Qt 6.7.3 下的重载二义性与 API 兼容问题。
- **Windows 打包修复**：`windeployqt` 现在随包部署 MSVC 运行库（`vcruntime140` / `vcruntime140_1` / `msvcp140`），并在打包脚本中校验，避免用户机器缺少 VC++ 运行库导致启动失败。
- **许可证识别修复**：MIT 正文与第三方组件声明分离到 `NOTICE`，恢复 GitHub 的 MIT 许可证识别。

### Added
- **Unified Diagnostics, Resilience & Observability (`app_diagnostics.h/.cpp`)**:
  - Added enumerable error codes (`AuraErrorCode`) and human-friendly Chinese error translation (`classifyHttpError`) so raw English network errors/stack traces never surface to users.
  - Added `CircuitBreaker` (auto-open on consecutive upstream failures with half-open probe recovery) and exponential-backoff + jitter retries (`retryBackoffDelayMs`) for interactive `ChatSession` requests without duplicating streamed text or DB writes.
  - Added structured JSONL logging (`logs/aurapet.jsonl`, 2 MB auto-rotation, `0600` owner-only permissions), automatic secret redaction (`redactSecrets`), `X-Request-Id` trace propagation across C++ Chat/TTS and Python `voice/server.py`, security audit events (`credentials.save_key`, `credentials.remove_key`, `chat.clear_history`), and Golden Signals metrics (traffic, error rate, P50/P95 latency).
- **CI/CD & Engineering Docs**:
  - Added `.github/workflows/ci.yml` (secret scan + macOS build + regression suites).
  - Added Architecture Decision Records (`docs/ADR.md`) and Tech Debt & Backup/Recovery Drill Ledger (`docs/TECH_DEBT.md`).
- **Regression Coverage (`--engineering-smoke`)**:
  - Added automated tests for error classification, secret redaction, circuit breaker state machine, golden signals percentile math, and idempotent ChatSession transient-503 auto-retry.

### Changed
- **Full Frontend/Backend Async Decoupling**:
  - Moved `PetInstance` action GIF SQLite BLOB loading/decoding and random speech recording reads/hashing off the Qt GUI main thread with in-memory action caching.
  - Added thread-safe in-memory API key caching in `chat_credentials.mm` and offloaded `ChatSession` SQLite reads/JSON serialization/history writes to background threads via `RoleLibrary::openReadOnly`.
  - Offloaded `SpeechPlayback` GPT-SoVITS WAV resampling to `QtConcurrent::run` and moved macOS `AVAudioPlayer` / `AVAudioEngine` initialization & playback onto dedicated serial GCD queues so GIF animation never stutters.
- **Quick Gather Formations, Visual Size Normalization & Dock Menu**:
  - Added boundary formations, soft-ball edge reflow toggle, organic drag-follow choreography, Space-switch formation restoration, multi-frame visual size normalization with fixed foot anchor, Preferences「统一开关」tab, and macOS Dock icon right-click menu.
