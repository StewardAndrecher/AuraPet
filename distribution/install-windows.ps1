[CmdletBinding()]
param(
    [ValidateSet("Choose", "AppOnly", "WithGptSovits", "WithVoice", "VoiceOnly")]
    [string]$Mode = "Choose",
    [switch]$NoLaunch,
    [switch]$UseMirror
)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$BundleDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$VersionFile = Join-Path $BundleDir "VERSION.txt"
$Version = if (Test-Path $VersionFile) { (Get-Content $VersionFile -Raw).Trim() } else { "1.0.35" }

$InstallDir = Join-Path $env:LOCALAPPDATA "AuraPet"
$AppDir = Join-Path $InstallDir "app"
$DataDir = Join-Path $env:LOCALAPPDATA "Gif-Pet\Gif-Pet"
$VoiceDataDir = Join-Path $DataDir "voice"
$GsvDataDir = Join-Path $DataDir "voice-gptsovits"
$SourceAppDir = Join-Path $BundleDir "AuraPet"
$BundledGsvDir = Join-Path $BundleDir "voice-gptsovits\GPT-SoVITS"
$HasBundledGsv = Test-Path (Join-Path $BundledGsvDir "api_v2.py")

if ($Mode -eq "Choose") {
    Write-Host "==========================================" -ForegroundColor Cyan
    if ($HasBundledGsv) {
        Write-Host "  AuraPet $Version Windows GPT-SoVITS v2Pro 全装包部署" -ForegroundColor Cyan
    } else {
        Write-Host "  AuraPet $Version Windows 懒人一键部署" -ForegroundColor Cyan
    }
    Write-Host "==========================================" -ForegroundColor Cyan
    Write-Host ""
    Write-Host "请选择安装模式："
    if ($HasBundledGsv) {
        Write-Host "  [1] 安装 AuraPet + 部署内置 GPT-SoVITS v2Pro 全量模型（推荐，免下载模型权重）"
        Write-Host "  [2] 仅安装 AuraPet 桌面应用（开箱即用，支持文字聊天与系统语音）"
        Write-Host "  [3] 仅部署内置 GPT-SoVITS v2Pro 语音模型与环境"
        Write-Host "  [0] 取消安装"
        Write-Host ""
        $choice = Read-Host "请输入编号 (默认 1)"
        switch ($choice.Trim()) {
            ""  { $Mode = "WithGptSovits" }
            "1" { $Mode = "WithGptSovits" }
            "2" { $Mode = "AppOnly" }
            "3" { $Mode = "VoiceOnly" }
            "0" { Write-Host "已取消安装。"; exit 0 }
            default { Write-Host "无效选项，已退出。"; exit 2 }
        }
    } else {
        Write-Host "  [1] 仅安装 AuraPet 桌面应用（推荐，开箱即用，支持文字聊天与系统语音）"
        Write-Host "  [2] 安装 AuraPet + 配置本机语音脚本目录（支持 GPT-SoVITS / 千问一键安装）"
        Write-Host "  [3] 仅配置本机语音脚本目录"
        Write-Host "  [0] 取消安装"
        Write-Host ""
        $choice = Read-Host "请输入编号 (默认 1)"
        switch ($choice.Trim()) {
            ""  { $Mode = "AppOnly" }
            "1" { $Mode = "AppOnly" }
            "2" { $Mode = "WithVoice" }
            "3" { $Mode = "VoiceOnly" }
            "0" { Write-Host "已取消安装。"; exit 0 }
            default { Write-Host "无效选项，已退出。"; exit 2 }
        }
    }
}

function Stop-RunningAuraPet {
    $procs = Get-Process -Name "AuraPet" -ErrorAction SilentlyContinue
    if ($procs) {
        Write-Host "正在关闭运行中的 AuraPet..." -ForegroundColor Yellow
        $procs | Stop-Process -Force -ErrorAction SilentlyContinue
        Start-Sleep -Milliseconds 600
    }
}

function New-Shortcut {
    param([string]$ShortcutPath, [string]$TargetPath, [string]$WorkingDir, [string]$Description)
    $wsh = New-Object -ComObject WScript.Shell
    $sc = $wsh.CreateShortcut($ShortcutPath)
    $sc.TargetPath = $TargetPath
    $sc.WorkingDirectory = $WorkingDir
    $sc.Description = $Description
    $sc.Save()
}

function Register-GifPetAssociation {
    param([string]$ExePath)
    $classesRoot = "HKCU:\Software\Classes"
    New-Item -Path "$classesRoot\.gifpet" -Force | Out-Null
    Set-ItemProperty -Path "$classesRoot\.gifpet" -Name "(Default)" -Value "AuraPet.RolePackage"
    New-Item -Path "$classesRoot\AuraPet.RolePackage" -Force | Out-Null
    Set-ItemProperty -Path "$classesRoot\AuraPet.RolePackage" -Name "(Default)" -Value "AuraPet 角色包"
    New-Item -Path "$classesRoot\AuraPet.RolePackage\DefaultIcon" -Force | Out-Null
    Set-ItemProperty -Path "$classesRoot\AuraPet.RolePackage\DefaultIcon" -Name "(Default)" -Value "`"$ExePath`",0"
    New-Item -Path "$classesRoot\AuraPet.RolePackage\shell\open\command" -Force | Out-Null
    Set-ItemProperty -Path "$classesRoot\AuraPet.RolePackage\shell\open\command" -Name "(Default)" -Value "`"$ExePath`" `"%1`""
}

function Install-DesktopApp {
    if (-not (Test-Path (Join-Path $SourceAppDir "AuraPet.exe"))) {
        throw "未找到 $SourceAppDir\AuraPet.exe，请先完整解压发行包后再运行安装脚本。"
    }
    Stop-RunningAuraPet

    New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
    $stageDir = Join-Path $InstallDir ".stage-$([Guid]::NewGuid().ToString('N').Substring(0,8))"
    Copy-Item -Path $SourceAppDir -Destination $stageDir -Recurse -Force

    if (Test-Path $AppDir) {
        $backupDir = Join-Path $InstallDir ".backup-$(Get-Date -Format 'yyyyMMdd-HHmmss')"
        Move-Item -Path $AppDir -Destination $backupDir -Force
        try {
            Move-Item -Path $stageDir -Destination $AppDir -Force
            Remove-Item -Path $backupDir -Recurse -Force -ErrorAction SilentlyContinue
        } catch {
            Move-Item -Path $backupDir -Destination $AppDir -Force -ErrorAction SilentlyContinue
            throw
        }
    } else {
        Move-Item -Path $stageDir -Destination $AppDir -Force
    }

    $exePath = Join-Path $AppDir "AuraPet.exe"
    $desktopShortcut = Join-Path ([Environment]::GetFolderPath("Desktop")) "AuraPet.lnk"
    $startMenuDir = Join-Path ([Environment]::GetFolderPath("Programs")) "AuraPet"
    New-Item -ItemType Directory -Path $startMenuDir -Force | Out-Null
    $startShortcut = Join-Path $startMenuDir "AuraPet.lnk"

    New-Shortcut -ShortcutPath $desktopShortcut -TargetPath $exePath -WorkingDir $AppDir -Description "AuraPet 桌面伙伴"
    New-Shortcut -ShortcutPath $startShortcut -TargetPath $exePath -WorkingDir $AppDir -Description "AuraPet 桌面伙伴"
    Register-GifPetAssociation -ExePath $exePath

    Write-Host "[成功] AuraPet $Version 已安装到：$AppDir" -ForegroundColor Green
    Write-Host "[成功] 已创建桌面与开始菜单快捷方式，并关联 .gifpet 角色包。" -ForegroundColor Green
}

function Install-BundledGptSovits {
    if (-not $HasBundledGsv) {
        throw "当前安装包不包含内置 GPT-SoVITS v2Pro 模型目录。"
    }
    $targetGsvRepo = Join-Path $GsvDataDir "GPT-SoVITS"
    New-Item -ItemType Directory -Path $targetGsvRepo -Force | Out-Null
    Write-Host "正在部署内置 GPT-SoVITS v2Pro 源码与预训练权重至：$targetGsvRepo ..." -ForegroundColor Cyan
    & robocopy $BundledGsvDir $targetGsvRepo /E /R:2 /W:1 /NFL /NDL /NJH /NJS | Out-Null
    if ($LASTEXITCODE -ge 8) {
        throw "复制内置 GPT-SoVITS 模型失败（退出码 $LASTEXITCODE）。"
    }
    Write-Host "[成功] 内置 GPT-SoVITS v2Pro 预训练模型已部署完成（无需重新下载权重）！" -ForegroundColor Green

    $setupScript = Join-Path $BundleDir "voice\setup_gptsovits.py"
    $python = Get-Command python -ErrorAction SilentlyContinue
    if (-not $python) { $python = Get-Command py -ErrorAction SilentlyContinue }
    if ($python -and (Test-Path $setupScript)) {
        Write-Host "正在初始化本机 GPT-SoVITS Python 依赖环境（自动匹配当前 NVIDIA CUDA / CPU）..." -ForegroundColor Cyan
        & $python.Source $setupScript install --install-dir $GsvDataDir --variant v2ProPlus
    } else {
        Write-Host "[提示] 未检测到 Python 3.11/3.12。安装 Python 后打开 AuraPet -> 右键「语音服务管理…」点击「一键下载安装」即可自动复用已部署的离线模型！" -ForegroundColor Yellow
    }
}

function Install-VoiceService {
    $sourceVoice = Join-Path $BundleDir "voice"
    if (-not (Test-Path (Join-Path $sourceVoice "server.py"))) {
        throw "当前安装包未包含 voice\server.py。"
    }
    New-Item -ItemType Directory -Path $VoiceDataDir -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $VoiceDataDir "logs") -Force | Out-Null
    Copy-Item -Path (Join-Path $sourceVoice "*") -Destination $VoiceDataDir -Recurse -Force

    $python = Get-Command python -ErrorAction SilentlyContinue
    if (-not $python) { $python = Get-Command py -ErrorAction SilentlyContinue }
    if (-not $python) {
        Write-Host "[提示] 未检测到 Python，请先安装 Python 3.11 或 3.12（勾选 Add Python to PATH），然后运行 $VoiceDataDir\start-voice.cmd。" -ForegroundColor Yellow
    } else {
        $venvDir = Join-Path $VoiceDataDir "venv"
        if (-not (Test-Path (Join-Path $venvDir "Scripts\python.exe"))) {
            Write-Host "正在创建本地语音虚拟环境..." -ForegroundColor Cyan
            & $python.Source -m venv $venvDir
        }
        $venvPy = Join-Path $venvDir "Scripts\python.exe"
        if (Test-Path (Join-Path $VoiceDataDir "requirements.txt")) {
            Write-Host "正在安装语音服务 Python 依赖..." -ForegroundColor Cyan
            & $venvPy -m pip install --upgrade pip | Out-Null
            & $venvPy -m pip install -r (Join-Path $VoiceDataDir "requirements.txt")
        }
    }

    $startCmd = @"
@echo off
chcp 65001 >nul
setlocal
set "VOICE_DIR=%~dp0"
if exist "%VOICE_DIR%venv\Scripts\python.exe" (
    set "PY=%VOICE_DIR%venv\Scripts\python.exe"
) else (
    set "PY=python"
)
start "AuraPet-Qwen-TTS" /min "%PY%" "%VOICE_DIR%server.py" --backend torch --voices "%VOICE_DIR%voices.json"
endlocal
"@
    $stopCmd = @"
@echo off
powershell -NoProfile -Command "Get-CimInstance Win32_Process | Where-Object { `$_.CommandLine -like '*server.py*' -and `$_.CommandLine -like '*AuraPet*' -or `$_.CommandLine -like '*Gif-Pet*voice*server.py*' } | ForEach-Object { Stop-Process -Id `$_.ProcessId -Force -ErrorAction SilentlyContinue }"
"@
    Set-Content -Path (Join-Path $VoiceDataDir "start-voice.cmd") -Value $startCmd -Encoding UTF8
    Set-Content -Path (Join-Path $VoiceDataDir "stop-voice.cmd") -Value $stopCmd -Encoding UTF8
    Write-Host "[成功] 语音服务目录已部署至：$VoiceDataDir" -ForegroundColor Green
}

if ($Mode -ne "VoiceOnly") { Install-DesktopApp }
if ($Mode -eq "WithGptSovits") {
    Install-BundledGptSovits
} elseif ($Mode -eq "WithVoice") {
    Install-VoiceService
} elseif ($Mode -eq "VoiceOnly") {
    if ($HasBundledGsv) { Install-BundledGptSovits } else { Install-VoiceService }
}

if ($Mode -ne "VoiceOnly" -and -not $NoLaunch) {
    Start-Process -FilePath (Join-Path $AppDir "AuraPet.exe") -WorkingDirectory $AppDir
}
