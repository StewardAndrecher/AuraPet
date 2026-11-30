# AuraPet v1.0.35

一次以「稳定退出 + 跨平台可发布」为目标的维护版。桌面宠物现在不会在退出时因为对象析构顺序而崩溃；macOS 与 Windows 两条构建链路都已跑通，Release 同时提供两平台安装包。

## 修复

- **退出崩溃根因**：修正 `DesktopPetManager` 成员析构顺序，`PetBlackboard` / `MacWindowLayerCoordinator` 现在先于宠物实例构造、晚于宠物实例销毁，消除历史 `EXC_BAD_ACCESS`。
- **Windows 编译**：修复 MSVC + Qt 6.7.3 下的多处兼容问题，包括 `speech_audio_win.cpp` 的 `qBound` 重载二义性、`role_package.cpp` / `voice_training.cpp` 的 `QString::arg` 二义性，以及 `random_speech.cpp` 对 `QJsonObject::cbegin/cend` 的调用。
- **Windows 打包**：CI 打包步骤改用 `QT_ROOT_DIR` 定位 Qt，`windeployqt` 可正常收集运行时与插件；同时把 MSVC 运行库（`vcruntime140` / `vcruntime140_1` / `msvcp140`）打进包内，避免用户机器缺少 VC++ 运行库导致启动失败。
- **CI 运行器**：GitHub 已于 2026-11-02 退役 `macos-14`，工作流迁移到 `macos-15`；发布工作流只在推送版本标签时触发，避免 main/tag 重复构建。
- **文档路径**：API Key、数据目录、日志路径统一为实际位置 `~/Library/Application Support/Gif-Pet/Gif-Pet/`（Windows 为 `%LOCALAPPDATA%\Gif-Pet\Gif-Pet\`）。
- **许可证识别**：MIT 正文与第三方组件声明分离，GitHub 现在正确识别为 MIT License。

## 下载

| 文件 | 适用 | 说明 |
| --- | --- | --- |
| `AuraPet-1.0.35-macOS-arm64-Light.zip` | macOS 15.0+，Apple Silicon | 约 40 MB，主程序 + 系统语音 + 原声播放 |
| `AuraPet-1.0.35-macOS-arm64-Qwen-Offline.zip` | macOS 15.0+，需要离线高拟真配音 | 约 1.2 GB，内置 Qwen3-TTS GGUF 权重 |
| `AuraPet-1.0.35-Windows-x64-Light.zip` | Windows 10 / 11 x64 | 约 58 MB，主程序 + 一键安装脚本 |
| `AuraPet-1.0.35-Kaltsit-RolePack.gifpet` | 可选角色包 | 授权凯尔希·思衡托角色包，约 49 MB |
| `AuraPet-1.0.35-Cover.png` | 宣传物料 | 1920×1080 发布海报 |
| `AuraPet-1.0.35-Teaser.mp4` | 宣传物料 | 15 秒 1080p 发布短片，含功能演示与下载二维码 |

校验值见 `AuraPet-1.0.35-SHA256SUMS.txt`。

## 安装

1. 下载对应压缩包并解压。
2. macOS：双击 `安装 AuraPet.command`，按提示选择安装；Windows：双击 `安装 AuraPet.bat`，输入 `1`。
3. 首次启动按引导拖入 `.gifpet` 角色包，或拖入任意透明 GIF / PNG。

> macOS 包使用 ad-hoc 签名，未做 Apple 公证。若首次打开被 Gatekeeper 拦截，请右键「打开」，或直接运行安装脚本。最低系统为 macOS 15.0（Apple Silicon），这是因为包内 `libavif` 依赖的 `minos` 为 15.0，而非 CMake 里写的 14.0。

## 已知限制

- Windows 包已由 CI 完整编译、通过回归测试并成功打出 zip，但尚未在真机做安装、启动、托盘与退出验收；如果你遇到问题，欢迎开 Issue 附上系统版本与日志。
- 应用内更新检查使用匿名 GitHub API，极端情况下会被限流；不影响使用，后续版本会改为 releases/latest 跳转解析。
- 历史 bundle id 仍为 `com.gifpet.desktop`，数据目录为 `Gif-Pet/Gif-Pet`，暂不做迁移以避免丢失已有角色与聊天记录。
