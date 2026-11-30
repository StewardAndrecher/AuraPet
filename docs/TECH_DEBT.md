# AuraPet 技术债账本与容灾恢复说明

## 1. 备份与恢复目标（RTO / RPO）及演练记录

- **存储范围**：本地角色库 SQLite 文件（含角色素材、动作槽、角色卡、音色语料、聊天记录与长期记忆）。
- **RPO（恢复点目标）**：
  - Schema 升级前自动触发 `VACUUM INTO` 一致性快照（`backups/before-upgrade-*.sqlite3`），升级场景 **RPO = 0**。
  - 日常使用支持随时一键「备份本地角色库…」生成独立 `.sqlite3` 完整快照（后台只读连接热备，不阻塞桌宠动画）。
- **RTO（恢复时间目标）**：单库 50–300 MB 场景下，通过 `RoleLibrary::restoreBackup()` 校验并原子替换恢复，**RTO < 5 秒**。
- **自动化恢复演练**：`tests/regressions.cpp` 中的 `testStorage()` 在每次 CI 与本地回归都会真实演练「建库 → 写入数据 → 备份快照 → 清空数据 → 从备份恢复 → 校验数据完整 → 拒绝自覆盖恢复」完整闭环。

## 2. 技术债账本（按优先级排序）

| 编号 | 模块 / 文件 | 现状与风险 | 计划治理方向 | 优先级 |
| --- | --- | --- | --- | :---: |
| TD-01 | `desktop_pet_manager.cpp` (已从 5100 行降至 687 行) | **已完成拆分**：已独立拆出 `pet_instance`、`pet_menu_theme`、`pet_formation_controller`、`pet_focus_chat_controller`、`pet_import_queue_controller`、`pet_menu_controller`、`pet_lifecycle_controller` 七个模块，`DesktopPetManager` 收口为薄协调门面 | 后续迭代中可进一步把 `PetInstance` 的右键菜单构筑抽离并补充管理器级集成测试 | 已完成 |
| TD-02 | `voice_training.cpp` & `role_library_dialog.cpp` | 部分 UI 与异步任务编排耦合在对话框内部 | 抽出独立 Service/Controller 层，补充接口契约测试 | P2 |
| TD-03 | `translations/aurapet_en.ts` | 部分新增中文菜单与设置文案尚未补齐英文翻译条目 | 定期运行 `lupdate` 补齐 `aurapet_en.ts` 并在 CI 检查未翻译项 | P2 |
| TD-04 | 诊断面板 UI | 黄金三指标与最近 JSONL 日志已落地底层，但偏好设置中尚无「诊断与导出日志」可视化入口 | 在偏好设置新增诊断页，展示 Chat/TTS 延迟分位、错误率与一键打开日志目录 | P2 |
| TD-05 | 压测基准 | 目前仅有功能与烟雾回归，缺少多宠（10+ 桌宠）高帧率 GIF 渲染的 CPU/内存基准测试 | 新增离屏性能基准脚本，量化记录不同桌宠数量下的帧率与内存水位 | P3 |
