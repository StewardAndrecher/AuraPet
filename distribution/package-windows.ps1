[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$BuiltExe,
    [Parameter(Mandatory = $true)][string]$QtBinDir,
    [Parameter(Mandatory = $true)][string]$OutputDir,
    [string]$VcpkgBinDir = "",
    [string]$GptSovitsBundleDir = ""
)

$ErrorActionPreference = "Stop"

$SourceDir = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$DistDir = Join-Path $SourceDir "distribution"
$Version = (Get-Content (Join-Path $SourceDir "VERSION.txt") -Raw).Trim()
$EditionLight = "AuraPet-$Version-Windows-x64-Light"
$EditionGsv = "AuraPet-$Version-Windows-x64-GPTSoVITS-v2Pro"

New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$OutputAbs = (Resolve-Path $OutputDir).Path
$WorkDir = Join-Path $OutputAbs ".assembly-$([Guid]::NewGuid().ToString('N').Substring(0,8))"
$StageDir = Join-Path $WorkDir $EditionLight
$AppDir = Join-Path $StageDir "AuraPet"

function Compress-DirectoryToZip {
    param([string]$SourceDirectory, [string]$DestinationZip)
    if (Test-Path $DestinationZip) { Remove-Item $DestinationZip -Force }
    # Prefer bsdtar / .NET ZipFile (supports >2GB ZIP64 cleanly; PowerShell 5.1 Compress-Archive fails >2GB)
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::CreateFromDirectory(
        $SourceDirectory,
        $DestinationZip,
        [System.IO.Compression.CompressionLevel]::Optimal,
        $true
    )
}

try {
    New-Item -ItemType Directory -Path $AppDir, (Join-Path $StageDir "voice"), (Join-Path $StageDir "licenses") -Force | Out-Null

    Copy-Item -Path $BuiltExe -Destination (Join-Path $AppDir "AuraPet.exe") -Force

    # Deploy Qt6 runtime & plugins (Widgets, Sql, Network, GIF/PNG/JPEG)
    $windeployqt = Join-Path $QtBinDir "windeployqt.exe"
    if (-not (Test-Path $windeployqt)) {
        throw "windeployqt.exe not found in $QtBinDir"
    }
    & $windeployqt --release --no-translations --dir $AppDir (Join-Path $AppDir "AuraPet.exe")

    # MSVC runtime must ship with the app: Windows 10/11 do not guarantee
    # vcruntime140_1.dll, and Qt's MSVC build links against it. windeployqt
    # only copies it when VCINSTALLDIR is visible, so fall back to vswhere.
    $runtimeDlls = @("vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll")
    if (-not (Test-Path (Join-Path $AppDir "vcruntime140.dll"))) {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
        if (Test-Path $vswhere) {
            $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
            if ($vsPath) {
                $vsPath = $vsPath.Trim()
                $redistRoot = Join-Path $vsPath "VC\Redist\MSVC"
                if (Test-Path $redistRoot) {
                    $crtDir = Get-ChildItem -Path (Join-Path $redistRoot "*\x64\Microsoft.VC*.CRT") -Directory -ErrorAction SilentlyContinue |
                        Sort-Object FullName -Descending | Select-Object -First 1
                    if ($crtDir) {
                        Copy-Item -Path (Join-Path $crtDir.FullName "*") -Destination $AppDir -Force
                    }
                }
            }
        }
    }

    foreach ($runtimeDll in $runtimeDlls) {
        $runtimePath = Join-Path $AppDir $runtimeDll
        if (-not (Test-Path $runtimePath)) {
            throw "MSVC runtime $runtimeDll was not deployed by windeployqt or the VC redist fallback"
        }
    }

    # Copy vcpkg runtime DLLs (libavif, aom, dav1d, archive, zlib, etc.)
    if ($VcpkgBinDir -and (Test-Path $VcpkgBinDir)) {
        Get-ChildItem -Path $VcpkgBinDir -Filter "*.dll" | ForEach-Object {
            Copy-Item -Path $_.FullName -Destination $AppDir -Force
        }
    }

    # Copy launcher scripts, docs, voice service scripts & licenses
    Copy-Item -Path (Join-Path $SourceDir "VERSION.txt") -Destination (Join-Path $StageDir "VERSION.txt") -Force
    Copy-Item -Path (Join-Path $DistDir "安装 AuraPet.bat") -Destination $StageDir -Force
    Copy-Item -Path (Join-Path $DistDir "install-windows.ps1") -Destination $StageDir -Force
    Copy-Item -Path (Join-Path $DistDir "开始使用.md") -Destination $StageDir -Force

    foreach ($voiceFile in @(
        "server.py", "metal_backend.py", "setup_qwen.py", "setup_gptsovits.py",
        "train_gptsovits.py", "train_role.py", "transcribe_role.py",
        "requirements.txt", "README.md", "voices.example.json"
    )) {
        $src = Join-Path $SourceDir "voice\$voiceFile"
        if (Test-Path $src) {
            Copy-Item -Path $src -Destination (Join-Path $StageDir "voice") -Force
        }
    }
    Copy-Item -Path (Join-Path $DistDir "models.sha256") -Destination (Join-Path $StageDir "voice") -Force
    Copy-Item -Path (Join-Path $DistDir "第三方组件.md") -Destination (Join-Path $StageDir "licenses") -Force
    Copy-Item -Path (Join-Path $SourceDir "LICENSE") -Destination (Join-Path $StageDir "licenses") -Force

    $ZipLightPath = Join-Path $OutputAbs "$EditionLight.zip"
    Compress-DirectoryToZip -SourceDirectory $StageDir -DestinationZip $ZipLightPath

    $checksumLines = @()
    $lightHash = (Get-FileHash -Path $ZipLightPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $checksumLines += "$lightHash  $EditionLight.zip"
    Write-Host "Created $ZipLightPath ($([math]::Round((Get-Item $ZipLightPath).Length / 1MB, 1)) MB)"

    if ($GptSovitsBundleDir) {
        if (-not (Test-Path (Join-Path $GptSovitsBundleDir "api_v2.py"))) {
            throw "GptSovitsBundleDir does not contain api_v2.py: $GptSovitsBundleDir"
        }
        $StageGsvDir = Join-Path $WorkDir $EditionGsv
        Copy-Item -Path $StageDir -Destination $StageGsvDir -Recurse -Force
        $GsvDestDir = Join-Path $StageGsvDir "voice-gptsovits\GPT-SoVITS"
        New-Item -ItemType Directory -Path $GsvDestDir -Force | Out-Null

        # Copy clean GPT-SoVITS v2Pro source + pretrained weights (exclude local venv, logs, personal trained weights, caches)
        $robocopyArgs = @(
            $GptSovitsBundleDir, $GsvDestDir,
            "/E", "/R:2", "/W:1", "/NFL", "/NDL", "/NJH", "/NJS",
            "/XD", ".git", ".venv", "logs", ".cache", "__pycache__",
                   "SoVITS_weights", "SoVITS_weights_v2", "SoVITS_weights_v2Pro", "SoVITS_weights_v2ProPlus",
                   "GPT_weights", "GPT_weights_v2", "GPT_weights_v2Pro", "GPT_weights_v2ProPlus",
                   "TEMP", "output",
            "/XF", "G2PWModel_1.1.zip", "*.pyc", "*.pyo", "*.log"
        )
        & robocopy @robocopyArgs | Out-Null
        if ($LASTEXITCODE -ge 8) {
            throw "robocopy failed copying GPT-SoVITS bundle (exit code $LASTEXITCODE)"
        }

        $ZipGsvPath = Join-Path $OutputAbs "$EditionGsv.zip"
        Compress-DirectoryToZip -SourceDirectory $StageGsvDir -DestinationZip $ZipGsvPath
        $gsvSizeBytes = (Get-Item $ZipGsvPath).Length
        $gsvSizeMB = [math]::Round($gsvSizeBytes / 1MB, 1)
        Write-Host "Created $ZipGsvPath ($gsvSizeMB MB)"
        if ($gsvSizeBytes -ge 2147483648) {
            throw "GPT-SoVITS bundle exceeds GitHub Release 2.0 GiB per-file limit ($gsvSizeMB MB)"
        }

        $gsvHash = (Get-FileHash -Path $ZipGsvPath -Algorithm SHA256).Hash.ToLowerInvariant()
        $checksumLines += "$gsvHash  $EditionGsv.zip"
    }

    Set-Content -Path (Join-Path $OutputAbs "AuraPet-$Version-Windows-SHA256SUMS.txt") -Value ($checksumLines -join "`n") -Encoding UTF8
} finally {
    if (Test-Path $WorkDir) {
        Remove-Item -Path $WorkDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
