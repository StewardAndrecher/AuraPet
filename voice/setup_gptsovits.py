#!/usr/bin/env python3
"""Cross-platform (macOS + Windows) one-click installer & local api_v2 launcher for GPT-SoVITS v2Pro / v2ProPlus."""

import argparse
import json
import os
from pathlib import Path
import platform
import re
import shutil
import signal
import subprocess
import sys
import urllib.parse
import urllib.request
import zipfile


def _force_utf8_streams():
    """Windows 控制台默认用 cp1252/cp936，直接 print 中文会抛 UnicodeEncodeError（GitHub Actions 上就是这样挂的）。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass


_force_utf8_streams()

GSV_REPO_PATH = "/RVC-Boss/GPT-SoVITS.git"
GSV_HF_REPO = "lj1995/GPT-SoVITS"

_child = None


def _interrupted(*_):
    if _child is not None and _child.poll() is None:
        try:
            if os.name == "nt":
                _child.terminate()
            else:
                os.killpg(_child.pid, signal.SIGTERM)
        except OSError:
            pass
    raise KeyboardInterrupt


def _build_url(scheme, host, path):
    return urllib.parse.urlunsplit((scheme, host, path, "", ""))


def _run(command, cwd=None, env=None, allow_fail=False):
    global _child
    kwargs = {
        "cwd": cwd,
        "env": env,
        "stdout": subprocess.PIPE,
        "stderr": subprocess.STDOUT,
        "text": True,
        "encoding": "utf-8",
        "errors": "replace",
        "bufsize": 1,
    }
    if os.name != "nt":
        kwargs["start_new_session"] = True
    with subprocess.Popen([str(a) for a in command], **kwargs) as proc:
        _child = proc
        for line in proc.stdout:
            print(line, end="", flush=True)
        code = proc.wait()
        _child = None
        if code != 0 and not allow_fail:
            raise RuntimeError(f"命令执行失败（退出码 {code}）。")
        return code


GSV_CORE_PKGS = [
    "numpy<2.0",
    "scipy",
    "librosa==0.10.2",
    "resampy",
    "numba",
    "soundfile",
    "ffmpeg-python",
    "imageio-ffmpeg",
    "av>=11",
    "onnxruntime",
    "einops",
    "tensorboard",
    "pytorch-lightning>=2.4",
    "torchmetrics<=1.5",
    "transformers>=4.51,<5",
    "peft<0.18.0",
    "sentencepiece",
    "huggingface-hub",
    "x_transformers",
    "rotary_embedding_torch",
    "fastapi>=0.115.2",
    "uvicorn",
    "pydantic<=2.10.6",
    "gradio<5",
    "pandas",
    "pyyaml",
    "psutil",
    "chardet",
    "tqdm",
    "jieba",
    "pypinyin",
    "cn2an",
    "g2p_en",
    "wordsegment",
    "LangSegment",
    "split-lang",
    "fast_langdetect>=0.3.1",
    "ToJyutping",
    "g2pk2",
    "ko_pron",
    "opencc",
    "nltk",
]


def _venv_scripts_dir(venv_dir):
    return venv_dir / ("Scripts" if os.name == "nt" else "bin")


def _venv_python(venv_dir):
    return _venv_scripts_dir(venv_dir) / ("python.exe" if os.name == "nt" else "python")


def _prepend_path(env, directory):
    dir_str = str(directory)
    current = env.get("PATH", "")
    parts = [p for p in current.split(os.pathsep) if p]
    if not any(os.path.normcase(p) == os.path.normcase(dir_str) for p in parts):
        env["PATH"] = dir_str + (os.pathsep + current if current else "")
    return env


def _probe_torch_spec(py_bin):
    code = (
        "import json\n"
        "out = {'torch': '', 'torchaudio': '', 'cuda': False}\n"
        "try:\n"
        "    import torch\n"
        "    out['torch'] = torch.__version__\n"
        "    out['cuda'] = bool(torch.cuda.is_available())\n"
        "except Exception:\n"
        "    pass\n"
        "try:\n"
        "    import torchaudio\n"
        "    out['torchaudio'] = torchaudio.__version__\n"
        "except Exception:\n"
        "    pass\n"
        "print(json.dumps(out))\n"
    )
    try:
        raw = subprocess.check_output([str(py_bin), "-c", code], stderr=subprocess.DEVNULL, text=True, timeout=20).strip()
        return json.loads(raw)
    except Exception:
        return {"torch": "", "torchaudio": "", "cuda": False}


def _ensure_jieba_fast_shim(py_bin):
    """Ensure `import jieba_fast` and `import jieba_fast.posseg` work even on machines without a C compiler."""
    check = subprocess.run(
        [str(py_bin), "-c", "import jieba_fast, jieba_fast.posseg"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
    )
    if check.returncode == 0:
        return
    try:
        site_dir = Path(
            subprocess.check_output(
                [str(py_bin), "-c", "import sysconfig; print(sysconfig.get_paths()['purelib'])"],
                stderr=subprocess.DEVNULL, text=True, timeout=10,
            ).strip()
        )
    except Exception:
        return
    pkg_dir = site_dir / "jieba_fast"
    pkg_dir.mkdir(parents=True, exist_ok=True)
    (pkg_dir / "__init__.py").write_text(
        "from jieba import *  # noqa: F401,F403\n"
        "import jieba as _jieba\n"
        "from jieba import posseg as posseg\n"
        "def __getattr__(name):\n"
        "    return getattr(_jieba, name)\n",
        encoding="utf-8",
    )
    (pkg_dir / "posseg.py").write_text(
        "from jieba.posseg import *  # noqa: F401,F403\n"
        "import jieba.posseg as _posseg\n"
        "def __getattr__(name):\n"
        "    return getattr(_posseg, name)\n",
        encoding="utf-8",
    )
    print("已配置纯 Python jieba_fast 兼容层（免 C++ 编译）。", flush=True)


def _ensure_bundled_ffmpeg(py_bin, venv_dir):
    """Provision a self-contained ffmpeg executable inside .venv so GPT-SoVITS load_audio() never fails."""
    scripts_dir = _venv_scripts_dir(venv_dir)
    target = scripts_dir / ("ffmpeg.exe" if os.name == "nt" else "ffmpeg")
    if target.is_file() and target.stat().st_size > 1_000_000:
        return target
    try:
        src_str = subprocess.check_output(
            [str(py_bin), "-c", "import imageio_ffmpeg; print(imageio_ffmpeg.get_ffmpeg_exe())"],
            stderr=subprocess.DEVNULL, text=True, timeout=20,
        ).strip()
        src = Path(src_str)
        if src.is_file() and src.stat().st_size > 1_000_000:
            scripts_dir.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, target)
            if os.name != "nt":
                target.chmod(target.stat().st_mode | 0o111)
            print(f"已内置 FFmpeg 可执行文件：{target}", flush=True)
            return target
    except Exception as exc:
        print(f"提示：内置 FFmpeg 失败（{exc}），将尝试使用系统 PATH 中的 ffmpeg。", flush=True)
    return None


def _ensure_nltk_data(venv_dir, bundled_nltk_dir=None):
    """Download NLTK corpora/taggers directly via curl/urllib into .venv/nltk_data so nltk>=3.10 pathsec
    never blocks users behind TUN/Fake-IP proxies (198.18.0.0/15)."""
    nltk_root = venv_dir / "nltk_data"
    if bundled_nltk_dir and Path(bundled_nltk_dir).is_dir():
        for sub in ("corpora", "taggers"):
            src_sub = Path(bundled_nltk_dir) / sub
            if src_sub.is_dir():
                dst_sub = nltk_root / sub
                dst_sub.mkdir(parents=True, exist_ok=True)
                shutil.copytree(src_sub, dst_sub, dirs_exist_ok=True)
    resources = (
        ("corpora", "cmudict"),
        ("taggers", "averaged_perceptron_tagger"),
        ("taggers", "averaged_perceptron_tagger_eng"),
    )
    curl = _find_curl()
    for subdir, name in resources:
        dest_dir = nltk_root / subdir / name
        if dest_dir.is_dir() and any(dest_dir.iterdir()):
            continue
        zip_path = nltk_root / subdir / f"{name}.zip"
        zip_path.parent.mkdir(parents=True, exist_ok=True)
        raw_url = f"https://raw.githubusercontent.com/nltk/nltk_data/gh-pages/packages/{subdir}/{name}.zip"
        mirror_base = os.environ.get("AURAPET_GITHUB_MIRROR", "https://ghfast.top").strip().rstrip("/")
        urls = [raw_url]
        if mirror_base and mirror_base.lower() not in ("none", "off", "0"):
            urls.append(f"{mirror_base}/{raw_url}")
        downloaded = False
        for url in urls:
            try:
                if curl:
                    res = subprocess.run(
                        [curl, "-fsSL", "--connect-timeout", "10", "--max-time", "45", "-o", str(zip_path), url],
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
                    )
                    if res.returncode == 0 and zip_path.is_file() and zip_path.stat().st_size > 1000:
                        downloaded = True
                        break
                else:
                    req = urllib.request.Request(url, headers={"User-Agent": "AuraPet-GSV/1.0"})
                    with urllib.request.urlopen(req, timeout=30) as resp:
                        data = resp.read()
                    if len(data) > 1000:
                        zip_path.write_bytes(data)
                        downloaded = True
                        break
            except Exception:
                continue
        if downloaded:
            try:
                with zipfile.ZipFile(zip_path, "r") as zf:
                    zf.extractall(zip_path.parent)
            except Exception:
                pass
            zip_path.unlink(missing_ok=True)


def _verify_gsv_imports(py_bin, venv_dir):
    env = _prepend_path(os.environ.copy(), _venv_scripts_dir(venv_dir))
    code = (
        "import importlib, shutil, sys\n"
        "mods = [\n"
        "    'numpy', 'scipy', 'librosa', 'resampy', 'soundfile', 'ffmpeg', 'gradio', 'pandas',\n"
        "    'yaml', 'transformers', 'pytorch_lightning', 'torchmetrics', 'tensorboard',\n"
        "    'psutil', 'einops', 'jieba', 'jieba_fast', 'pypinyin', 'cn2an', 'g2p_en',\n"
        "    'wordsegment', 'split_lang', 'fast_langdetect', 'opencc', 'x_transformers',\n"
        "    'rotary_embedding_torch', 'fastapi', 'uvicorn', 'pydantic', 'pyopenjtalk',\n"
        "]\n"
        "missing = []\n"
        "for m in mods:\n"
        "    try:\n"
        "        importlib.import_module(m)\n"
        "    except Exception as e:\n"
        "        missing.append(f'{m}: {e}')\n"
        "import numpy, transformers\n"
        "if int(numpy.__version__.split('.')[0]) >= 2:\n"
        "    missing.append(f'numpy version {numpy.__version__} >= 2.0')\n"
        "if int(transformers.__version__.split('.')[0]) >= 5:\n"
        "    missing.append(f'transformers version {transformers.__version__} >= 5.0')\n"
        "if not shutil.which('ffmpeg'):\n"
        "    missing.append('ffmpeg executable not found in PATH')\n"
        "if missing:\n"
        "    print('\\n'.join(missing), file=sys.stderr)\n"
        "    sys.exit(1)\n"
        "print('GPT-SoVITS 运行环境自检通过。')\n"
    )
    _run([str(py_bin), "-c", code], env=env)


def _find_curl():
    if sys.platform == "darwin" and Path("/usr/bin/curl").is_file():
        return "/usr/bin/curl"
    return shutil.which("curl") or shutil.which("curl.exe")


def _probe_host(host, timeout=4.0):
    url = _build_url("https", host, "/")
    curl = _find_curl()
    if curl:
        try:
            res = subprocess.run(
                [curl, "-sI", "--connect-timeout", str(int(timeout)), "--max-time", str(int(timeout) + 2), url],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
            )
            return res.returncode == 0
        except OSError:
            pass
    try:
        req = urllib.request.Request(url, method="HEAD", headers={"User-Agent": "AuraPet-GSV/1.0"})
        with urllib.request.urlopen(req, timeout=timeout):
            return True
    except Exception:
        return False


def _select_hf_endpoint():
    existing = os.environ.get("HF_ENDPOINT", "").strip()
    if existing:
        return existing.rstrip("/")
    if _probe_host("huggingface.co", timeout=3.5):
        return _build_url("https", "huggingface.co", "")
    print("检测到直连 huggingface.co 较慢或不可达，自动切换镜像源 hf-mirror.com …", flush=True)
    return _build_url("https", "hf-mirror.com", "")


def _has_nvidia_gpu():
    smi = shutil.which("nvidia-smi")
    if not smi:
        return False
    try:
        res = subprocess.run([smi, "-L"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, timeout=5)
        return res.returncode == 0 and "GPU" in res.stdout
    except Exception:
        return False


def _detect_nvidia_cuda_tag(venv_py_minor):
    """Select the highest PyTorch CUDA wheel tag supported by the user's real NVIDIA driver & GPU."""
    smi = shutil.which("nvidia-smi")
    driver_ver = (12, 4)
    gpu_name = ""
    if smi:
        try:
            out = subprocess.check_output([smi], stderr=subprocess.DEVNULL, text=True, timeout=5)
            m = re.search(r"CUDA Version:\s*(\d+)\.(\d+)", out)
            if m:
                driver_ver = (int(m.group(1)), int(m.group(2)))
        except Exception:
            pass
        try:
            gpu_name = subprocess.check_output(
                [smi, "--query-gpu=name", "--format=csv,noheader"],
                stderr=subprocess.DEVNULL, text=True, timeout=5,
            ).strip().upper()
        except Exception:
            pass
    # Blackwell (RTX 50xx) requires CUDA 12.8 wheels when driver supports >= 12.8
    if ("RTX 50" in gpu_name or "B100" in gpu_name or "B200" in gpu_name) and driver_ver >= (12, 8):
        return "cu128"
    if driver_ver >= (12, 6) and venv_py_minor >= 13:
        return "cu126"
    if driver_ver >= (12, 4):
        return "cu124"
    if driver_ver >= (12, 1):
        return "cu121"
    return "cu118"


def _gpu_supports_safe_fp16():
    """Disable FP16 on older Pascal/GTX16 cards where GPT-SoVITS produces NaN gradients/outputs."""
    smi = shutil.which("nvidia-smi")
    if not smi:
        return False
    try:
        name = subprocess.check_output(
            [smi, "--query-gpu=name", "--format=csv,noheader"],
            stderr=subprocess.DEVNULL, text=True, timeout=5,
        ).strip().upper()
    except Exception:
        return True
    if not name:
        return False
    unsafe_tokens = ("1630", "1650", "1660", "1050", "1060", "1070", "1080", "P40", "P100", "P4 ", "MX")
    return not any(tok in name for tok in unsafe_tokens)


def _repo_dir(install_dir):
    return install_dir / "GPT-SoVITS"


def _weights_present(repo_dir, variant):
    pm = repo_dir / "GPT_SoVITS" / "pretrained_models"
    sovits_name = "s2Gv2ProPlus.pth" if variant == "v2ProPlus" else "s2Gv2Pro.pth"
    required = [
        pm / "s1v3.ckpt",
        pm / "v2Pro" / sovits_name,
        pm / "sv" / "pretrained_eres2netv2w24s4ep4.ckpt",
        pm / "chinese-hubert-base" / "config.json",
        pm / "chinese-roberta-wwm-ext-large" / "config.json",
    ]
    return all(p.is_file() and p.stat().st_size > 0 for p in required)


def _write_tts_config(repo_dir, variant, is_half):
    cfg_dir = repo_dir / "GPT_SoVITS" / "configs"
    cfg_dir.mkdir(parents=True, exist_ok=True)
    sovits_file = "s2Gv2ProPlus.pth" if variant == "v2ProPlus" else "s2Gv2Pro.pth"
    device = "cuda" if is_half else "cpu"
    content = (
        "custom:\n"
        "  bert_base_path: GPT_SoVITS/pretrained_models/chinese-roberta-wwm-ext-large\n"
        "  cnhuhbert_base_path: GPT_SoVITS/pretrained_models/chinese-hubert-base\n"
        f"  device: {device}\n"
        f"  is_half: {'true' if is_half else 'false'}\n"
        "  t2s_weights_path: GPT_SoVITS/pretrained_models/s1v3.ckpt\n"
        f"  version: {variant}\n"
        f"  vits_weights_path: GPT_SoVITS/pretrained_models/v2Pro/{sovits_file}\n"
    )
    (cfg_dir / "aurapet_tts_infer.yaml").write_text(content, encoding="utf-8")


def cmd_status(args):
    install_dir = args.install_dir.resolve()
    repo = _repo_dir(install_dir)
    venv_py = _venv_python(repo / ".venv")
    meta_path = install_dir / "installed.json"
    variant = "v2ProPlus"
    if meta_path.is_file():
        try:
            variant = json.loads(meta_path.read_text(encoding="utf-8")).get("variant", "v2ProPlus")
        except Exception:
            pass
    installed = (
        (repo / "api_v2.py").is_file()
        and venv_py.is_file()
        and _weights_present(repo, variant)
    )
    print(json.dumps({
        "installed": installed,
        "root": str(repo),
        "variant": variant,
        "python": str(venv_py) if venv_py.is_file() else "",
    }, ensure_ascii=False), flush=True)


def cmd_install(args):
    install_dir = args.install_dir.resolve()
    install_dir.mkdir(parents=True, exist_ok=True)
    repo = _repo_dir(install_dir)
    variant = args.variant

    env = os.environ.copy()
    env.setdefault("PIP_DISABLE_PIP_VERSION_CHECK", "1")
    env.setdefault("PYTHONUNBUFFERED", "1")
    env.setdefault("GIT_TERMINAL_PROMPT", "0")

    if not (repo / "api_v2.py").is_file():
        git = shutil.which("git")
        if not git and os.name == "nt":
            for cand in (
                Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "Git" / "cmd" / "git.exe",
                Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Git" / "cmd" / "git.exe",
                Path(os.environ.get("LOCALAPPDATA", "")) / "Programs" / "Git" / "cmd" / "git.exe",
            ):
                if cand.is_file():
                    git = str(cand)
                    break
        if not git:
            raise RuntimeError("未检测到 Git，请先安装 Git（Windows 可从 git-scm.com 安装，macOS 可执行 xcode-select --install）后重试。")
        if repo.exists():
            shutil.rmtree(repo, ignore_errors=True)
        print("[1/4] 正在克隆 GPT-SoVITS 官方源码仓库…", flush=True)
        repo_url = _build_url("https", "github.com", GSV_REPO_PATH)
        if _run([git, "clone", "--depth", "1", repo_url, str(repo)], env=env, allow_fail=True) != 0:
            shutil.rmtree(repo, ignore_errors=True)
            raise RuntimeError("克隆 GPT-SoVITS 仓库失败，请检查网络连接或稍后重试。")
    else:
        print("[1/4] 已检测到本地 GPT-SoVITS 源码目录，跳过克隆。", flush=True)

    venv_dir = repo / ".venv"
    py_bin = _venv_python(venv_dir)
    uv = shutil.which("uv")
    if not uv:
        local_uv = Path.home() / ".local" / "bin" / ("uv.exe" if os.name == "nt" else "uv")
        if local_uv.is_file():
            uv = str(local_uv)

    print("[2/4] 正在初始化隔离 Python 运行环境与依赖（首次需几分钟）…", flush=True)
    if not py_bin.is_file():
        if uv:
            py_target = "3.11" if sys.version_info >= (3, 13) else sys.executable
            if _run([uv, "venv", "--python", py_target, str(venv_dir)], env=env, allow_fail=True) != 0:
                _run([sys.executable, "-m", "venv", str(venv_dir)], env=env)
        else:
            _run([sys.executable, "-m", "venv", str(venv_dir)], env=env)

    pypi_mirrors = [[], ["-i", _build_url("https", "pypi.tuna.tsinghua.edu.cn", "/simple")]]

    def pip_install(pkgs, extra_args=None, allow_fail=False):
        extra_args = extra_args or []
        for mirror in pypi_mirrors:
            if uv:
                cmd = [uv, "pip", "install", "--python", str(py_bin)]
            else:
                cmd = [str(py_bin), "-m", "pip", "install", "--prefer-binary"]
            if _run([*cmd, *mirror, *extra_args, *pkgs], env=env, allow_fail=True) == 0:
                return True
        if allow_fail:
            return False
        raise RuntimeError(f"安装依赖失败：{', '.join(pkgs)}")

    if not uv:
        _run([str(py_bin), "-m", "pip", "install", "--upgrade", "pip"], env=env, allow_fail=True)

    # Probe actual venv Python version (uv may have provisioned Python 3.11 even if host is 3.13)
    venv_py_minor = sys.version_info.minor
    try:
        ver_out = subprocess.check_output(
            [str(py_bin), "-c", "import sys; print(sys.version_info.minor)"],
            stderr=subprocess.DEVNULL, text=True, timeout=10,
        ).strip()
        venv_py_minor = int(ver_out)
    except Exception:
        pass

    has_cuda = (os.name == "nt" or platform.system() == "Linux") and _has_nvidia_gpu()
    cuda_tag = _detect_nvidia_cuda_tag(venv_py_minor) if has_cuda else ""
    torch_spec = _probe_torch_spec(py_bin)
    if has_cuda:
        if "+cu" not in torch_spec.get("torch", ""):
            print(f"检测到 NVIDIA 显卡，正在安装 CUDA ({cuda_tag}) 版 PyTorch…", flush=True)
            pip_install(
                ["torch", "torchaudio"],
                extra_args=["--index-url", _build_url("https", "download.pytorch.org", f"/whl/{cuda_tag}")],
            )
            torch_spec = _probe_torch_spec(py_bin)
        else:
            print(f"已检测到 CUDA 版 PyTorch ({torch_spec['torch']})，跳过重复安装。", flush=True)
    else:
        if not torch_spec.get("torch"):
            print("正在安装 PyTorch 与音频依赖…", flush=True)
            pip_install(["torch", "torchaudio"])
            torch_spec = _probe_torch_spec(py_bin)

    # Lock installed CUDA torch/torchaudio versions so PyPI resolution never downgrades them to CPU wheels.
    core_pkgs = list(GSV_CORE_PKGS)
    extra_dep_args = []
    if has_cuda and "+cu" in torch_spec.get("torch", ""):
        detected_tag = torch_spec["torch"].split("+")[-1]
        core_pkgs.append(f"torch=={torch_spec['torch']}")
        if torch_spec.get("torchaudio"):
            core_pkgs.append(f"torchaudio=={torch_spec['torchaudio']}")
        extra_dep_args.extend(["--extra-index-url", _build_url("https", "download.pytorch.org", f"/whl/{detected_tag}")])
        if uv:
            extra_dep_args.extend(["--index-strategy", "unsafe-best-match"])
    if venv_py_minor >= 13:
        core_pkgs.extend(["standard-aifc", "audioop-lts"])
    if sys.platform != "win32":
        core_pkgs.append("python_mecab_ko")

    print("正在安装 GPT-SoVITS 完整训练与推理依赖（含 ffmpeg-python、pytorch-lightning、多语种 G2P）…", flush=True)
    pip_install(core_pkgs, extra_args=extra_dep_args)

    # Prefer wheel-packaged pyopenjtalk-plus (drop-in replacement for pyopenjtalk with prebuilt Windows/macOS wheels).
    if not pip_install(["pyopenjtalk-plus"], extra_args=extra_dep_args, allow_fail=True):
        pip_install(["pyopenjtalk>=0.4.1"], extra_args=extra_dep_args, allow_fail=True)

    _ensure_jieba_fast_shim(py_bin)
    _ensure_bundled_ffmpeg(py_bin, venv_dir)
    _ensure_nltk_data(venv_dir, bundled_nltk_dir=repo / "nltk_data")
    _verify_gsv_imports(py_bin, venv_dir)

    pm_dir = repo / "GPT_SoVITS" / "pretrained_models"
    pm_dir.mkdir(parents=True, exist_ok=True)
    (pm_dir / "fast_langdetect").mkdir(parents=True, exist_ok=True)
    if _weights_present(repo, variant):
        print(f"[3/4] 已检测到内置/本地 GPT-SoVITS {variant} 预训练权重，跳过模型下载。", flush=True)
    else:
        print(f"[3/4] 正在下载 GPT-SoVITS {variant} 官方预训练权重（约 2.2 GB，支持断点续传）…", flush=True)
        hf_endpoint = _select_hf_endpoint()
        dl_env = env.copy()
        dl_env["HF_ENDPOINT"] = hf_endpoint
        dl_env["HF_HUB_DISABLE_TELEMETRY"] = "1"
        patterns = [
            "s1v3.ckpt",
            f"v2Pro/s2G{variant}.pth",
            f"v2Pro/s2D{variant}.pth",
            "sv/pretrained_eres2netv2w24s4ep4.ckpt",
            "chinese-hubert-base/*",
            "chinese-roberta-wwm-ext-large/*",
        ]
        dl_code = (
            "from huggingface_hub import snapshot_download; "
            f"snapshot_download(repo_id={GSV_HF_REPO!r}, local_dir={str(pm_dir)!r}, "
            f"allow_patterns={patterns!r})"
        )
        _run([str(py_bin), "-c", dl_code], env=dl_env)

    if not _weights_present(repo, variant):
        raise RuntimeError("预训练权重下载不完整，请重新点击「一键下载安装」继续断点续传。")

    print("[4/4] 正在生成 AuraPet 专用 api_v2 配置文件…", flush=True)
    _write_tts_config(repo, variant, is_half=(has_cuda and _gpu_supports_safe_fp16()))
    meta = {
        "installed": True,
        "variant": variant,
        "root": str(repo),
        "python": str(py_bin),
        "cuda": has_cuda,
    }
    (install_dir / "installed.json").write_text(json.dumps(meta, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"GPT-SoVITS {variant} 安装完成！现在可以直接点击「启动本地服务」。", flush=True)


def _serve_process_with_cleanup(cmd, cwd, env):
    """Run a long-lived TTS server cleanly without leaving orphan child trees or broken stdout pipes."""
    cmd_str = [str(a) for a in cmd]
    if os.name != "nt":
        os.chdir(str(cwd))
        os.execvpe(cmd_str[0], cmd_str, env)

    # On Windows: inherit parent stdout/stderr directly (no brittle intermediate pipe) and bind the child
    # process tree to a Kill-On-Job-Close Job Object so exiting AuraPet or this wrapper ALWAYS terminates
    # api_v2.py (including uv trampoline children) cleanly.
    global _child
    job_handle = None
    try:
        import ctypes
        from ctypes import wintypes

        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel32.CreateJobObjectW.restype = wintypes.HANDLE
        kernel32.CreateJobObjectW.argtypes = [wintypes.LPVOID, wintypes.LPCWSTR]
        kernel32.SetInformationJobObject.restype = wintypes.BOOL
        kernel32.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD]
        kernel32.AssignProcessToJobObject.restype = wintypes.BOOL
        kernel32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
        kernel32.CloseHandle.argtypes = [wintypes.HANDLE]

        class JOBOBJECT_BASIC_LIMIT_INFORMATION(ctypes.Structure):
            _fields_ = [
                ("PerProcessUserTimeLimit", ctypes.c_int64),
                ("PerJobUserTimeLimit", ctypes.c_int64),
                ("LimitFlags", wintypes.DWORD),
                ("MinimumWorkingSetSize", ctypes.c_size_t),
                ("MaximumWorkingSetSize", ctypes.c_size_t),
                ("ActiveProcessLimit", wintypes.DWORD),
                ("Affinity", ctypes.c_size_t),
                ("PriorityClass", wintypes.DWORD),
                ("SchedulingClass", wintypes.DWORD),
            ]

        class IO_COUNTERS(ctypes.Structure):
            _fields_ = [(n, ctypes.c_uint64) for n in (
                "ReadOperationCount", "WriteOperationCount", "OtherOperationCount",
                "ReadTransferCount", "WriteTransferCount", "OtherTransferCount",
            )]

        class JOBOBJECT_EXTENDED_LIMIT_INFORMATION(ctypes.Structure):
            _fields_ = [
                ("BasicLimitInformation", JOBOBJECT_BASIC_LIMIT_INFORMATION),
                ("IoInfo", IO_COUNTERS),
                ("ProcessMemoryLimit", ctypes.c_size_t),
                ("JobMemoryLimit", ctypes.c_size_t),
                ("PeakProcessMemoryUsed", ctypes.c_size_t),
                ("PeakJobMemoryUsed", ctypes.c_size_t),
            ]

        job = kernel32.CreateJobObjectW(None, None)
        if job:
            info = JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
            info.BasicLimitInformation.LimitFlags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            if kernel32.SetInformationJobObject(job, 9, ctypes.byref(info), ctypes.sizeof(info)):
                job_handle = job
            else:
                kernel32.CloseHandle(job)
    except Exception:
        job_handle = None

    with subprocess.Popen(cmd_str, cwd=cwd, env=env) as proc:
        _child = proc
        if job_handle is not None:
            try:
                import ctypes
                ctypes.WinDLL("kernel32").AssignProcessToJobObject(job_handle, int(proc._handle))
            except Exception:
                pass
        code = proc.wait()
        _child = None
    if job_handle is not None:
        try:
            import ctypes
            ctypes.WinDLL("kernel32").CloseHandle(job_handle)
        except Exception:
            pass
    if code != 0:
        raise RuntimeError(f"服务进程异常退出（错误码 {code}）。")


def cmd_serve(args):
    install_dir = args.install_dir.resolve()
    repo = _repo_dir(install_dir)
    py_bin = _venv_python(repo / ".venv")
    api_script = repo / "api_v2.py"
    if not api_script.is_file() or not py_bin.is_file():
        raise RuntimeError("尚未完成 GPT-SoVITS 安装，请先点击「一键下载安装」。")
    cfg_path = repo / "GPT_SoVITS" / "configs" / "aurapet_tts_infer.yaml"
    if not cfg_path.is_file():
        _write_tts_config(repo, args.variant, is_half=(_has_nvidia_gpu() and _gpu_supports_safe_fp16()))
    (repo / "GPT_SoVITS" / "pretrained_models" / "fast_langdetect").mkdir(parents=True, exist_ok=True)

    env = os.environ.copy()
    env.setdefault("PYTHONUNBUFFERED", "1")
    env.setdefault("TORCH_FORCE_NO_WEIGHTS_ONLY_LOAD", "1")
    _prepend_path(env, _venv_scripts_dir(repo / ".venv"))
    env["PYTHONPATH"] = str(repo) + os.pathsep + str(repo / "GPT_SoVITS")

    # Quick self-heal check for lightweight inference runtime deps (e.g. resampy omitted by upstream requirements.txt)
    if subprocess.run([str(py_bin), "-c", "import resampy, ffmpeg"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False).returncode != 0:
        uv = shutil.which("uv")
        if not uv:
            local_uv = Path.home() / ".local" / "bin" / ("uv.exe" if os.name == "nt" else "uv")
            if local_uv.is_file():
                uv = str(local_uv)
        print("检测到缺少推理依赖（resampy / ffmpeg-python），正在自动补齐…", flush=True)
        for mirror in ([], ["-i", _build_url("https", "pypi.tuna.tsinghua.edu.cn", "/simple")]):
            cmd = [uv, "pip", "install", "--python", str(py_bin), "--no-deps"] if uv else [str(py_bin), "-m", "pip", "install", "--no-deps"]
            if _run([*cmd, *mirror, "resampy", "ffmpeg-python"], env=env, allow_fail=True) == 0:
                break

    host = "localhost"
    print(f"正在启动 GPT-SoVITS api_v2 服务（http://{host}:{args.port}）…", flush=True)
    _serve_process_with_cleanup(
        [str(py_bin), "-u", str(api_script), "-a", host, "-p", str(args.port), "-c", str(cfg_path)],
        cwd=repo, env=env,
    )


def cmd_bundle_models(args):
    """Prepare a clean, redistribution-ready GPT-SoVITS v2Pro / v2ProPlus source + pretrained weights directory."""
    install_dir = args.install_dir.resolve()
    install_dir.mkdir(parents=True, exist_ok=True)
    repo = _repo_dir(install_dir)
    variant = args.variant

    git = shutil.which("git")
    if not git:
        raise RuntimeError("未检测到 git，无法拉取 GPT-SoVITS 源码。")
    env = os.environ.copy()
    env.setdefault("PYTHONUNBUFFERED", "1")
    env.setdefault("GIT_TERMINAL_PROMPT", "0")
    env.setdefault("HF_HUB_DISABLE_TELEMETRY", "1")

    if not (repo / "api_v2.py").is_file():
        if repo.exists():
            shutil.rmtree(repo, ignore_errors=True)
        print("[1/3] 正在克隆 GPT-SoVITS 官方源码仓库…", flush=True)
        repo_url = _build_url("https", "github.com", GSV_REPO_PATH)
        _run([git, "clone", "--depth", "1", repo_url, str(repo)], env=env)
    git_dir = repo / ".git"
    if git_dir.exists():
        shutil.rmtree(git_dir, ignore_errors=True)

    pm_dir = repo / "GPT_SoVITS" / "pretrained_models"
    pm_dir.mkdir(parents=True, exist_ok=True)
    (pm_dir / "fast_langdetect").mkdir(parents=True, exist_ok=True)

    print(f"[2/3] 正在下载 GPT-SoVITS {variant} 官方预训练权重…", flush=True)
    patterns = [
        "s1v3.ckpt",
        f"v2Pro/s2G{variant}.pth",
        f"v2Pro/s2D{variant}.pth",
        "sv/pretrained_eres2netv2w24s4ep4.ckpt",
        "chinese-hubert-base/*",
        "chinese-roberta-wwm-ext-large/*",
    ]
    if args.include_both_v2pro:
        other = "v2Pro" if variant == "v2ProPlus" else "v2ProPlus"
        patterns.extend([f"v2Pro/s2G{other}.pth", f"v2Pro/s2D{other}.pth"])

    dl_env = env.copy()
    dl_env["HF_ENDPOINT"] = _select_hf_endpoint()
    dl_code = (
        "from huggingface_hub import snapshot_download; "
        f"snapshot_download(repo_id={GSV_HF_REPO!r}, local_dir={str(pm_dir)!r}, "
        f"allow_patterns={patterns!r})"
    )
    _run([sys.executable, "-c", dl_code], env=dl_env)
    cache_dir = pm_dir / ".cache"
    if cache_dir.exists():
        shutil.rmtree(cache_dir, ignore_errors=True)

    if not _weights_present(repo, variant):
        raise RuntimeError("GPT-SoVITS 预训练权重不完整。")

    print("[3/3] 正在预置 NLTK 词典与默认配置…", flush=True)
    _ensure_nltk_data(repo)
    _write_tts_config(repo, variant, is_half=True)
    print(f"GPT-SoVITS {variant} 离线模型目录已就绪：{repo}", flush=True)


def main():
    parser = argparse.ArgumentParser(description="AuraPet GPT-SoVITS v2Pro / v2ProPlus 一键安装与服务管理")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_status = sub.add_parser("status")
    p_status.add_argument("--install-dir", type=Path, required=True)

    p_install = sub.add_parser("install")
    p_install.add_argument("--install-dir", type=Path, required=True)
    p_install.add_argument("--variant", choices=("v2ProPlus", "v2Pro"), default="v2ProPlus")

    p_bundle = sub.add_parser("bundle-models")
    p_bundle.add_argument("--install-dir", type=Path, required=True)
    p_bundle.add_argument("--variant", choices=("v2ProPlus", "v2Pro"), default="v2ProPlus")
    p_bundle.add_argument("--include-both-v2pro", action="store_true")

    p_serve = sub.add_parser("serve")
    p_serve.add_argument("--install-dir", type=Path, required=True)
    p_serve.add_argument("--port", type=int, default=9880)
    p_serve.add_argument("--variant", choices=("v2ProPlus", "v2Pro"), default="v2ProPlus")

    args = parser.parse_args()
    if args.cmd == "status":
        cmd_status(args)
    elif args.cmd == "install":
        cmd_install(args)
    elif args.cmd == "bundle-models":
        cmd_bundle_models(args)
    elif args.cmd == "serve":
        cmd_serve(args)


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, _interrupted)
    signal.signal(signal.SIGINT, _interrupted)
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except Exception as exc:
        print(f"GPT-SoVITS 管理任务未完成：{exc}", file=sys.stderr, flush=True)
        sys.exit(1)
