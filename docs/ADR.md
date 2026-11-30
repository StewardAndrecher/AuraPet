# AuraPet 架构决策记录（ADR）

## ADR-001：活跃窗口下第二浮现层（macOS）
- **背景**：传统桌宠在「始终置顶」时遮挡编码/文档输入，取消置顶后又迅速被后台旧窗口淹没。
- **决策**：通过原生 Cocoa `NSWindow` 层级协调器（`mac_window_layer.mm`）监听前台应用切换，在非置顶模式下将桌宠精准维持在「当前活跃窗口之下、其余后台窗口之上」。
- **取舍**：依赖 macOS 原生 AppKit API，Windows 端保留置顶/普通层级切换，通过平台隔离文件解耦。

## ADR-002：SQLite WAL 模式 + 后台只读连接隔离
- **背景**：Qt 的 `QSqlDatabase` 连接不可跨线程共享；在主线程直接读写 BLOB 或执行 fsync 会冻结 GIF 渲染。
- **决策**：主库启用 SQLite WAL 模式（SQLite ≥ 3.51.3）与 `QSQLITE_BUSY_TIMEOUT=3000`，新增 `RoleLibrary::openReadOnly()` 供后台工作线程创建短生命周期只读连接，写操作（聊天记录落库、备份快照）在独立连接/事务中完成。
- **取舍**：后台任务需遵守内存数据库（`:memory:`，用于单元测试）回退同步路径的约定，确保测试零竞态。

## ADR-003：前端感知层与后端耗时任务全链路异步解耦
- **背景**：双击桌宠触发动作 GIF 时，若主线程同步执行 Keychain IPC、SQLite BLOB 读取、WAV 重采样或 CoreAudio 引擎启动，`QMovie` 动画会出现 100–400 ms 可感知卡顿。
- **决策**：
  1. 动作 GIF 与本地录音通过 `QtConcurrent::run` 加载并做内存缓存；
  2. API Key 读取加线程安全内存缓存（修改/删除时即时失效）；
  3. macOS `AVAudioPlayer` / `AVAudioEngine` 迁至独立 GCD 串行队列，主线程仅无锁读取原子进度；
  4. `ChatSession` 请求准备、JSON 序列化及回复写库全部异步化。

## ADR-004：API Key 按端点隔离存储与白名单导出
- **背景**：切换 AI 服务地址或分享 `.gifpet` 角色包时，存在密钥泄漏到第三方服务器或他人的风险。
- **决策**：按端点 SHA-256 哈希分文件存储密钥（macOS `0600` 账户私有目录 / Windows DPAPI），切换端点强制二次确认数据披露；`.gifpet` 导出采用严格字段白名单，绝不包含密钥、端点、聊天记录或记忆。

## ADR-005：轻量化韧性与可观测体系（零外部依赖）
- **背景**：桌面端无法依赖重型 APM/Prometheus 栈，但仍需快速定位「哪个请求慢了 / 错在哪一步」并防止下游故障拖死主流程。
- **决策**：内置 `app_diagnostics.h/.cpp` 提供统一错误码 + 中文人话映射、`X-Request-Id` 全链路透传（C++ ↔ Python `voice/server.py`）、带自动轮转和密钥脱敏的本地 JSONL 日志、黄金三指标（流量/错误率/P50/P95），以及面向交互式聊天的指数退避抖动重试 + 熔断器。
