# AuraPet v1.0.35

一次面向「极致轻量无感、macOS + Windows 双端原生顺滑体验与本地音色训练/推理全链路打通」的全面重构版。本次 Release 精简整理为三个核心发行包：**macOS 轻装包**、**Windows 轻装包** 与 **Windows GPT-SoVITS v2Pro 全装包**。

## 核心更新与修复

- **表层 / 后端彻底解耦 & 零卡顿渲染**：
  - 新增后台线程解码器 `PetAnimationPlayer`、后台网络层 `BackgroundNetwork` 与硬件自适应参数配置 `RuntimeProfile`（按本机内存、CPU 核数与屏幕刷新率动态调整缓存上限与拖拽/动画节拍，零写死）。
  - 角色库改用后台只读 SQLite 异步加载与离主线程动图预览，打开角色库与切换展示不再阻塞桌宠 GIF 动画。
- **macOS & Windows 三模式窗口层级重构**：
  - 彻底移除早期 `yieldToOwnDialogs` 降级逻辑，提供 **保持置顶 / 普通窗口 / 活跃窗口下第二层** 三种独立模式：
    - **保持置顶**：始终浮现最上层，Windows 采用 `WM_MOUSEACTIVATE (MA_NOACTIVATE)`、macOS 采用非激活 `NSPanel`，在桌宠遮挡本应用窗口时点击与拖动绝不强抢或拉起本应用焦点；
    - **普通窗口**：新点击任何窗口（含 AuraPet 自身窗口）自然覆盖桌宠，点击桌宠即可浮现最上层；
    - **活跃窗口下第二层**：正常被当前最上层活跃窗口（含本应用对话框）遮挡，不被旧窗口埋没；
  - 新开任意 AuraPet 窗口自动可靠浮现最前层；角色库点击召唤桌宠如被窗口遮挡会自动侧边露头并弹跳 + 胶囊 Toast 提示。
- **语音等待反馈 & 防重入**：
  - 无论是否接入 AI API，双击随机发言、测试语音、固定事件台词在使用本地 TTS 合成时均立即给予点头、呼吸动效与分阶段气泡等待反馈；
  - 自动发言在途期间（AI 请求 / 录音加载 / 本地 TTS 合成播放）自动忽略重复双击，避免取消前一次请求。
- **本地音色训练与 TTS 全链路修复**：
  - 角色卡内置离线台词识别引擎（Whisper）一键下载安装；
  - GPT-SoVITS v2Pro / v2ProPlus 自动匹配 CUDA 版本、纯 Python `jieba_fast` 兼容层、内置 FFmpeg、代理安全的 NLTK 词典预置、自动补齐 `resampy` 与 `fast_langdetect` 目录，以及 Windows Job Object 子进程树干净回收。

## 下载（三大发行包）

| 文件 | 适用平台 | 说明 |
| --- | --- | --- |
| `AuraPet-1.0.35-macOS-arm64-Light.zip` | macOS 15.0+（Apple Silicon） | **macOS 轻装包**：约 40 MB，主程序 + 系统语音 + 原声播放 + 一键安装脚本 |
| `AuraPet-1.0.35-Windows-x64-Light.zip` | Windows 10 / 11 x64 | **Windows 轻装包**：约 58 MB，主程序 + MSVC 运行库 + 一键安装脚本（可按需一键安装本地语音） |
| `AuraPet-1.0.35-Windows-x64-GPTSoVITS-v2Pro.zip` | Windows 10 / 11 x64（推荐 NVIDIA 显卡） | **Windows GPT-SoVITS v2Pro 全装包**：约 1.4 GB，包含 Windows 主程序 + 官方 GPT-SoVITS 源码与完整 v2ProPlus 离线预训练权重（`s1v3`、`s2Gv2ProPlus`、`s2Dv2ProPlus`、`chinese-hubert-base`、`chinese-roberta-wwm-ext-large`、`sv`、`nltk_data`），一键安装免下模型 |

校验值见 `AuraPet-1.0.35-SHA256SUMS.txt`。

## 安装指南

1. 下载对应压缩包并完整解压。
2. **macOS**：双击 `安装 AuraPet.command` 按提示完成安装。
3. **Windows 轻装包 / GPT-SoVITS v2Pro 全装包**：双击 `安装 AuraPet.bat`，按默认选项 `1` 一键部署（全装包会自动部署离线模型并匹配本机 GPU/CUDA 环境）。
4. 首次启动可直接拖入 `.gifpet` 角色包或任意透明 GIF / PNG / AVIF。

> macOS 包使用 ad-hoc 签名，首次打开若被 Gatekeeper 拦截，请右键「打开」或直接运行安装脚本。
