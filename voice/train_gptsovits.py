#!/usr/bin/env python3
"""Export standard GPT-SoVITS v2Pro / v2ProPlus dataset (and optionally run local fine-tuning) for an AuraPet role."""

import argparse
from contextlib import closing
import io
import json
import os
from pathlib import Path
import platform
import re
import shutil
import signal
import sqlite3
import subprocess
import sys
import time
import urllib.parse
import urllib.request
import wave
import zipfile

AUDIO_KEY = re.compile(r"voice/corpus/(zh|ja|en)/([0-9]{3})\.wav")
GSV_LANG_TAG = {"zh": "ZH", "ja": "JA", "en": "EN"}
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


def _run(command, cwd=None, env=None):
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
        if code != 0:
            raise RuntimeError(f"子进程退出异常（错误码 {code}）。")


def _wav_duration(blob):
    with wave.open(io.BytesIO(blob), "rb") as w:
        rate = w.getframerate()
        frames = w.getnframes()
        return (frames / rate) if rate > 0 else 0.0


def _sanitize_exp_name(role_id):
    cleaned = re.sub(r"[^A-Za-z0-9_-]+", "_", role_id).strip("_")
    return f"aurapet_{cleaned[:24] or 'role'}"


def _export_dataset(database, role_id, dest, variant):
    uri = database.resolve().as_uri() + "?mode=ro"
    by_lang = {}
    missing = 0
    with closing(sqlite3.connect(uri, uri=True, timeout=5)) as conn:
        row = conn.execute(
            "SELECT transcripts, voices, card FROM role_share WHERE role_id=?",
            (role_id,),
        ).fetchone()
        if row is None:
            raise ValueError("当前角色还没有导入训练语料。")
        transcripts = json.loads(row[0] or "{}")
        voices = json.loads(row[1] or "{}")
        card = json.loads(row[2] or "{}")
        role_name = (card.get("name") or "").strip() or role_id
        cursor = conn.execute(
            "SELECT path, bytes FROM role_share_files WHERE role_id=? AND path LIKE 'voice/corpus/%' ORDER BY path",
            (role_id,),
        )
        for path, raw in cursor:
            match = AUDIO_KEY.fullmatch(path)
            if match is None:
                continue
            lang, ident = match.groups()
            text = (transcripts.get(path) or "").strip()
            if not text:
                missing += 1
                continue
            try:
                sec = _wav_duration(raw)
            except wave.Error:
                continue
            if not (0.2 <= sec <= 60.0):
                continue
            lang_dir = dest / "dataset" / lang
            wav_dir = lang_dir / "wav"
            wav_dir.mkdir(parents=True, exist_ok=True)
            wav_path = wav_dir / f"{ident}.wav"
            wav_path.write_bytes(raw)
            by_lang.setdefault(lang, []).append({
                "wav": str(wav_path.resolve()),
                "text": text.replace("|", " ").replace("\n", " ").strip(),
                "duration": sec,
            })

    if not by_lang:
        raise ValueError("当前角色没有带台词的有效录音（请先自动识别或填写台词）。")
    if missing:
        print(f"提示：已自动跳过 {missing} 条无台词录音。", flush=True)

    exp_name = _sanitize_exp_name(role_id)
    refs = {}
    lists = {}
    for lang, rows in by_lang.items():
        lang_dir = dest / "dataset" / lang
        list_path = lang_dir / f"{lang}.list"
        tag = GSV_LANG_TAG[lang]
        lines = [f"{r['wav']}|{exp_name}_{lang}|{tag}|{r['text']}\n" for r in rows]
        list_path.write_text("".join(lines), encoding="utf-8")
        lists[lang] = str(list_path.resolve())

        # Pick a strict 3-10s reference clip closest to 5.5s (GPT-SoVITS requires 3-10s ref audio).
        in_range = [r for r in rows if 3.0 <= r["duration"] <= 10.0 and len(r["text"]) <= 300]
        pool = in_range or rows
        best = min(pool, key=lambda r: abs(r["duration"] - 5.5))
        ref_dir = dest / "ref"
        ref_dir.mkdir(parents=True, exist_ok=True)
        ref_wav = ref_dir / f"{lang}_ref.wav"
        shutil.copy2(best["wav"], ref_wav)
        (ref_dir / f"{lang}_ref.txt").write_text(best["text"], encoding="utf-8")
        refs[lang] = {
            "ref_audio": str(ref_wav.resolve()),
            "prompt_text": best["text"],
            "prompt_lang": lang,
            "duration": round(best["duration"], 2),
        }
        total_sec = sum(r["duration"] for r in rows)
        print(
            f"[{lang}] 已导出 {len(rows)} 条标准 GPT-SoVITS 语料（共 {total_sec:.1f} 秒），"
            f"精选参考音 {best['duration']:.1f} 秒。",
            flush=True,
        )

    guide = (
        f"AuraPet -> GPT-SoVITS ({variant}) 语料导出包\n"
        f"角色：{role_name} ({role_id})\n"
        f"推荐模型版本：{variant}（对游戏解包短语音容错高、音色还原度佳）\n\n"
        "使用方法：\n"
        "1. 在 GPT-SoVITS WebUI（建议 Windows NVIDIA 显卡 8GB+ 显存或云端 GPU）打开「1-GPT-SoVITS-TTS」；\n"
        "2. 在「1A-训练集格式化工具」中填入下方 .list 文件路径与对应 wav 目录，版本选择 "
        f"{variant}，点击「一键三连」；\n"
        "3. 在「1B-微调训练」中依次训练 SoVITS（建议 8 epoch）与 GPT（建议 15 epoch）；\n"
        "4. 训练完成后启动 GPT-SoVITS 的 api_v2.py（默认 127.0.0.1:9880），回到 AuraPet「回复语音设置…」选择 "
        "GPT-SoVITS 引擎并填入生成的 .ckpt 与 .pth 路径即可。\n\n"
        "已导出的标注清单：\n"
        + "\n".join(f"  - {lang}: {p}" for lang, p in lists.items())
        + "\n\n已精选的 3–10 秒参考音频（也可直接用于零样本推理）：\n"
        + "\n".join(
            f"  - {lang}: {info['ref_audio']} ({info['duration']}s)\n    台词：{info['prompt_text']}"
            for lang, info in refs.items()
        )
        + "\n"
    )
    (dest / "README_GPT-SoVITS导入说明.txt").write_text(guide, encoding="utf-8")
    return exp_name, lists, refs


def _find_gsv_python(gsv_root):
    candidates = [
        gsv_root / "runtime" / "python.exe",
        gsv_root / "runtime" / "python",
        gsv_root / ".venv" / "Scripts" / "python.exe",
        gsv_root / ".venv" / "bin" / "python",
        gsv_root / "venv" / "Scripts" / "python.exe",
        gsv_root / "venv" / "bin" / "python",
    ]
    for p in candidates:
        if p.is_file():
            return p
    found = shutil.which("python3") or shutil.which("python")
    return Path(found) if found else None


def _probe_cuda_info(python_bin):
    code = (
        "import json\n"
        "info = {'cuda': False, 'vram_gb': 0.0, 'free_vram_gb': 0.0, 'gpu_name': '', 'ram_gb': 8.0, 'torch': '', 'torchaudio': ''}\n"
        "try:\n"
        "    import psutil\n"
        "    info['ram_gb'] = round(psutil.virtual_memory().total / (1024 ** 3), 2)\n"
        "except Exception:\n"
        "    pass\n"
        "try:\n"
        "    import torch\n"
        "    info['torch'] = torch.__version__\n"
        "    if torch.cuda.is_available():\n"
        "        info['cuda'] = True\n"
        "        props = torch.cuda.get_device_properties(0)\n"
        "        info['vram_gb'] = round(props.total_memory / (1024 ** 3), 2)\n"
        "        info['gpu_name'] = str(props.name or '')\n"
        "        try:\n"
        "            free_b, _ = torch.cuda.mem_get_info(0)\n"
        "            info['free_vram_gb'] = round(free_b / (1024 ** 3), 2)\n"
        "        except Exception:\n"
        "            info['free_vram_gb'] = info['vram_gb']\n"
        "except Exception:\n"
        "    pass\n"
        "try:\n"
        "    import torchaudio\n"
        "    info['torchaudio'] = torchaudio.__version__\n"
        "except Exception:\n"
        "    pass\n"
        "print(json.dumps(info))\n"
    )
    try:
        out = subprocess.check_output(
            [str(python_bin), "-c", code],
            stderr=subprocess.DEVNULL, text=True, timeout=20,
        ).strip()
        return json.loads(out)
    except Exception:
        return {"cuda": False, "vram_gb": 0.0, "free_vram_gb": 0.0, "gpu_name": "", "ram_gb": 8.0, "torch": "", "torchaudio": ""}


def _gpu_supports_safe_fp16(gpu_name):
    upper = (gpu_name or "").upper()
    if not upper:
        return True
    unsafe_tokens = ("1630", "1650", "1660", "1050", "1060", "1070", "1080", "P40", "P100", "P4 ", "MX")
    return not any(tok in upper for tok in unsafe_tokens)


def _adaptive_dataloader_workers(ram_gb):
    """Choose a lean DataLoader worker count (>= 1 to satisfy GPT-SoVITS persistent_workers/prefetch_factor)."""
    cpus = os.cpu_count() or 2
    if cpus <= 4 or ram_gb < 11.5:
        return 1
    if os.name == "nt":
        return 2 if ram_gb < 24.0 else min(3, max(2, cpus // 4))
    return max(1, min(4, cpus // 4))


def _prepend_path(env, directory):
    dir_str = str(directory)
    current = env.get("PATH", "")
    parts = [p for p in current.split(os.pathsep) if p]
    if not any(os.path.normcase(p) == os.path.normcase(dir_str) for p in parts):
        env["PATH"] = dir_str + (os.pathsep + current if current else "")
    return env


def _build_url(scheme, host, path):
    return urllib.parse.urlunsplit((scheme, host, path, "", ""))


def _ensure_jieba_fast_shim(python_bin):
    check = subprocess.run(
        [str(python_bin), "-c", "import jieba_fast, jieba_fast.posseg"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False,
    )
    if check.returncode == 0:
        return
    try:
        site_dir = Path(
            subprocess.check_output(
                [str(python_bin), "-c", "import sysconfig; print(sysconfig.get_paths()['purelib'])"],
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


def _ensure_bundled_ffmpeg(python_bin):
    scripts_dir = python_bin.parent
    target = scripts_dir / ("ffmpeg.exe" if os.name == "nt" else "ffmpeg")
    if target.is_file() and target.stat().st_size > 1_000_000:
        return target
    try:
        src_str = subprocess.check_output(
            [str(python_bin), "-c", "import imageio_ffmpeg; print(imageio_ffmpeg.get_ffmpeg_exe())"],
            stderr=subprocess.DEVNULL, text=True, timeout=20,
        ).strip()
        src = Path(src_str)
        if src.is_file() and src.stat().st_size > 1_000_000:
            shutil.copy2(src, target)
            if os.name != "nt":
                target.chmod(target.stat().st_mode | 0o111)
            print(f"已自动配置内置 FFmpeg：{target}", flush=True)
            return target
    except Exception:
        pass
    return None


def _ensure_nltk_data(venv_dir):
    """Provision NLTK cmudict/tagger data directly into .venv/nltk_data, bypassing nltk>=3.10 pathsec
    which falsely blocks TUN/Fake-IP proxies (198.18.x.x)."""
    nltk_root = venv_dir / "nltk_data"
    resources = (
        ("corpora", "cmudict"),
        ("taggers", "averaged_perceptron_tagger"),
        ("taggers", "averaged_perceptron_tagger_eng"),
    )
    curl = shutil.which("curl") or shutil.which("curl.exe")
    if sys.platform == "darwin" and Path("/usr/bin/curl").is_file():
        curl = "/usr/bin/curl"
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


def _ensure_gsv_runtime_ready(python_bin, cuda_info):
    """Self-heal missing GPT-SoVITS Python packages, incompatible versions, and bundled ffmpeg before training."""
    probe_env = _prepend_path(os.environ.copy(), python_bin.parent)
    probe_code = (
        "import importlib, json, shutil\n"
        "mods = [\n"
        "    'numpy', 'scipy', 'librosa', 'resampy', 'soundfile', 'ffmpeg', 'gradio', 'pandas',\n"
        "    'yaml', 'transformers', 'pytorch_lightning', 'torchmetrics', 'tensorboard',\n"
        "    'psutil', 'einops', 'jieba', 'jieba_fast', 'pypinyin', 'cn2an', 'g2p_en',\n"
        "    'wordsegment', 'split_lang', 'fast_langdetect', 'opencc', 'x_transformers',\n"
        "    'rotary_embedding_torch', 'pyopenjtalk', 'imageio_ffmpeg',\n"
        "]\n"
        "issues = []\n"
        "for m in mods:\n"
        "    try:\n"
        "        importlib.import_module(m)\n"
        "    except Exception:\n"
        "        issues.append(m)\n"
        "try:\n"
        "    import numpy\n"
        "    if int(numpy.__version__.split('.')[0]) >= 2:\n"
        "        issues.append('numpy>=2')\n"
        "except Exception:\n"
        "    pass\n"
        "try:\n"
        "    import transformers\n"
        "    if int(transformers.__version__.split('.')[0]) >= 5:\n"
        "        issues.append('transformers>=5')\n"
        "except Exception:\n"
        "    pass\n"
        "try:\n"
        "    import pydantic\n"
        "    parts = [int(x) for x in pydantic.__version__.split('.')[:2]]\n"
        "    if parts[0] > 2 or (parts[0] == 2 and parts[1] > 10):\n"
        "        issues.append('pydantic>2.10')\n"
        "except Exception:\n"
        "    pass\n"
        "if not shutil.which('ffmpeg'):\n"
        "    issues.append('ffmpeg-cli')\n"
        "print(json.dumps(issues))\n"
    )
    try:
        raw = subprocess.check_output(
            [str(python_bin), "-c", probe_code], env=probe_env, stderr=subprocess.DEVNULL, text=True, timeout=25,
        ).strip()
        issues = json.loads(raw)
    except Exception:
        issues = ["probe-failed"]

    if not issues:
        _ensure_nltk_data(python_bin.parent.parent)
        return

    print(f"检测到 GPT-SoVITS 环境缺少或版本不兼容的组件（{', '.join(issues[:8])}），正在自动补齐修复…", flush=True)
    uv = shutil.which("uv")
    if not uv:
        local_uv = Path.home() / ".local" / "bin" / ("uv.exe" if os.name == "nt" else "uv")
        if local_uv.is_file():
            uv = str(local_uv)

    repair_pkgs = [
        "numpy<2.0", "scipy", "librosa==0.10.2", "resampy", "numba", "soundfile",
        "ffmpeg-python", "imageio-ffmpeg", "av>=11", "onnxruntime", "einops",
        "tensorboard", "pytorch-lightning>=2.4", "torchmetrics<=1.5",
        "transformers>=4.51,<5", "peft<0.18.0", "sentencepiece", "huggingface-hub",
        "x_transformers", "rotary_embedding_torch", "fastapi>=0.115.2", "uvicorn",
        "pydantic<=2.10.6", "gradio<5", "pandas", "pyyaml", "psutil", "chardet", "tqdm",
        "jieba", "pypinyin", "cn2an", "g2p_en", "wordsegment", "LangSegment",
        "split-lang", "fast_langdetect>=0.3.1", "ToJyutping", "g2pk2", "ko_pron", "opencc", "nltk",
    ]
    extra_args = []
    torch_ver = cuda_info.get("torch", "")
    ta_ver = cuda_info.get("torchaudio", "")
    if "+cu" in torch_ver:
        cuda_tag = torch_ver.split("+")[-1]
        repair_pkgs.append(f"torch=={torch_ver}")
        if ta_ver:
            repair_pkgs.append(f"torchaudio=={ta_ver}")
        extra_args.extend(["--extra-index-url", _build_url("https", "download.pytorch.org", f"/whl/{cuda_tag}")])
        if uv:
            extra_args.extend(["--index-strategy", "unsafe-best-match"])

    install_env = os.environ.copy()
    install_env.setdefault("PIP_DISABLE_PIP_VERSION_CHECK", "1")
    install_env.setdefault("PYTHONUNBUFFERED", "1")
    mirrors = [[], ["-i", _build_url("https", "pypi.tuna.tsinghua.edu.cn", "/simple")]]

    def _try_install(pkgs, allow_fail=False):
        for mirror in mirrors:
            cmd = (
                [uv, "pip", "install", "--python", str(python_bin)]
                if uv else [str(python_bin), "-m", "pip", "install", "--prefer-binary"]
            )
            try:
                _run([*cmd, *mirror, *extra_args, *pkgs], env=install_env)
                return True
            except RuntimeError:
                continue
        if allow_fail:
            return False
        raise RuntimeError(f"自动补齐 GPT-SoVITS 依赖失败：{', '.join(pkgs[:6])}")

    _try_install(repair_pkgs)
    if not _try_install(["pyopenjtalk-plus"], allow_fail=True):
        _try_install(["pyopenjtalk>=0.4.1"], allow_fail=True)

    _ensure_jieba_fast_shim(python_bin)
    _ensure_bundled_ffmpeg(python_bin)
    _ensure_nltk_data(python_bin.parent.parent)
    print("GPT-SoVITS 训练环境自动修复完成。", flush=True)


def _merge_text_parts(opt_dir, all_parts=1):
    merged = []
    for i_part in range(all_parts):
        part_path = opt_dir / f"2-name2text-{i_part}.txt"
        if part_path.is_file():
            content = part_path.read_text(encoding="utf-8").strip("\n")
            if content:
                merged.extend(content.split("\n"))
            part_path.unlink(missing_ok=True)
    if not merged:
        raise RuntimeError("文本音素提取未生成有效数据（2-name2text.txt 为空），请检查上方日志。")
    out_path = opt_dir / "2-name2text.txt"
    out_path.write_text("\n".join(merged) + "\n", encoding="utf-8")
    return len(merged)


def _merge_semantic_parts(opt_dir, all_parts=1):
    merged = ["item_name\tsemantic_audio"]
    for i_part in range(all_parts):
        part_path = opt_dir / f"6-name2semantic-{i_part}.tsv"
        if part_path.is_file():
            content = part_path.read_text(encoding="utf-8").strip("\n")
            if content:
                merged.extend(content.split("\n"))
            part_path.unlink(missing_ok=True)
    if len(merged) <= 1:
        raise RuntimeError("语义特征提取未生成有效数据（6-name2semantic.tsv 为空），请检查音频格式与上方日志。")
    out_path = opt_dir / "6-name2semantic.tsv"
    out_path.write_text("\n".join(merged) + "\n", encoding="utf-8")
    return len(merged) - 1


def _latest_matching(directory, pattern, after_ts):
    if not directory.is_dir():
        return ""
    matches = [p for p in directory.glob(pattern) if p.is_file() and p.stat().st_mtime >= after_ts - 2]
    if not matches:
        return ""
    return str(max(matches, key=lambda p: p.stat().st_mtime).resolve())


def _try_local_gsv_train(gsv_root, variant, device, exp_name, lists, gpt_epochs, sovits_epochs):
    weights = {}
    if not gsv_root:
        print(
            "未指定本机 GPT-SoVITS 安装目录，已完成标准语料包导出（点击「打开训练目录」即可查看 .list 与参考音）。",
            flush=True,
        )
        return weights

    root = Path(gsv_root).expanduser().resolve()
    if not (root / "GPT_SoVITS").is_dir():
        print(
            f"提示：所选目录 {root} 中未找到 GPT_SoVITS/ 子目录，已仅保留标准语料导出包。",
            flush=True,
        )
        return weights

    python_bin = _find_gsv_python(root)
    if not python_bin:
        print("提示：未在 GPT-SoVITS 目录中找到可用的 Python 环境，已保留标准语料导出包。", flush=True)
        return weights

    cuda_info = _probe_cuda_info(python_bin)
    has_cuda = bool(cuda_info.get("cuda")) and device != "cpu"
    if platform.system() == "Darwin" and device == "auto":
        print(
            "检测到当前为 macOS：GPT-SoVITS 官方不建议在 Mac GPU 上训练（音质会明显下降）。\n"
            "已为你导出完整标准语料包与 3–10 秒参考音，可直接放到 Windows NVIDIA 显卡或云端 GPU 上微调；\n"
            "同时已自动把参考音绑定到 AuraPet 的 GPT-SoVITS 播放配置，启动 api_v2.py 后即可先体验零样本发音。",
            flush=True,
        )
        return weights

    if not has_cuda and device == "auto":
        print(
            "未检测到可用 NVIDIA CUDA 显卡，已保留标准语料导出包（如需强行在 CPU 上训练，可在训练设置中切换为「强制 CPU」）。",
            flush=True,
        )
        return weights

    _ensure_gsv_runtime_ready(python_bin, cuda_info)

    version_tag = "v2ProPlus" if variant == "v2ProPlus" else "v2Pro"
    pm_dir = root / "GPT_SoVITS" / "pretrained_models"
    (pm_dir / "fast_langdetect").mkdir(parents=True, exist_ok=True)
    bert_dir = pm_dir / "chinese-roberta-wwm-ext-large"
    hubert_dir = pm_dir / "chinese-hubert-base"
    sv_ckpt = pm_dir / "sv" / "pretrained_eres2netv2w24s4ep4.ckpt"
    pretrained_s2G = pm_dir / "v2Pro" / f"s2G{version_tag}.pth"
    pretrained_s2D = pm_dir / "v2Pro" / f"s2D{version_tag}.pth"
    pretrained_s1 = pm_dir / "s1v3.ckpt"
    s2_cfg_rel = f"GPT_SoVITS/configs/s2{version_tag}.json"
    s2_cfg_abs = root / s2_cfg_rel
    s1_cfg_abs = root / "GPT_SoVITS" / "configs" / "s1longer-v2.yaml"

    missing_files = [
        str(p.relative_to(root))
        for p in (bert_dir, hubert_dir, sv_ckpt, pretrained_s2G, pretrained_s2D, pretrained_s1, s2_cfg_abs, s1_cfg_abs)
        if not p.exists()
    ]
    if missing_files:
        raise RuntimeError(
            "GPT-SoVITS 预训练模型或配置文件不完整（缺少："
            + ", ".join(missing_files)
            + "），请点击「本机服务 / 更新…」重新补齐下载。"
        )

    vram_gb = float(cuda_info.get("vram_gb") or 0.0)
    free_vram_gb = float(cuda_info.get("free_vram_gb") or vram_gb)
    ram_gb = float(cuda_info.get("ram_gb") or 8.0)
    use_half = has_cuda and _gpu_supports_safe_fp16(cuda_info.get("gpu_name", ""))
    num_workers = _adaptive_dataloader_workers(ram_gb)
    print(
        f"检测到本机 GPT-SoVITS 目录 {root}（版本：{version_tag}，"
        f"{f'CUDA 可用 / {vram_gb:.1f} GB 显存（可用 {free_vram_gb:.1f} GB）' if has_cuda else 'CPU 模式'}，"
        f"{'FP16' if use_half else 'FP32'}，数据加载线程 {num_workers}），正在开始自动预处理与微调训练…",
        flush=True,
    )
    prep_dir = root / "GPT_SoVITS" / "prepare_datasets"
    if not (prep_dir / "1-get-text.py").is_file():
        print("提示：当前 GPT-SoVITS 目录缺少标准预处理脚本，请通过其 WebUI 导入已导出的 .list 文件。", flush=True)
        return weights

    sovits_weight_dir = root / f"SoVITS_weights_{version_tag}"
    gpt_weight_dir = root / f"GPT_weights_{version_tag}"
    sovits_weight_dir.mkdir(parents=True, exist_ok=True)
    gpt_weight_dir.mkdir(parents=True, exist_ok=True)
    tmp_dir = root / "TEMP"
    tmp_dir.mkdir(parents=True, exist_ok=True)

    for lang, list_path in lists.items():
        lang_exp = f"{exp_name}_{lang}"
        opt_dir = root / "logs" / lang_exp
        opt_dir.mkdir(parents=True, exist_ok=True)

        # Clear stale merged/part outputs & prior checkpoints so re-training uses the current corpus cleanly.
        for stale in (
            opt_dir / "2-name2text.txt",
            opt_dir / "2-name2text-0.txt",
            opt_dir / "6-name2semantic.tsv",
            opt_dir / "6-name2semantic-0.tsv",
        ):
            stale.unlink(missing_ok=True)
        for stale_dir in (
            opt_dir / f"logs_s2_{version_tag}",
            opt_dir / f"logs_s1_{version_tag}",
            opt_dir / "logs_s1",
        ):
            if stale_dir.is_dir():
                shutil.rmtree(stale_dir, ignore_errors=True)

        env = _prepend_path(os.environ.copy(), python_bin.parent)
        env.update({
            "inp_text": list_path,
            "inp_wav_dir": str(Path(list_path).parent / "wav"),
            "exp_name": lang_exp,
            "opt_dir": str(opt_dir),
            "i_part": "0",
            "all_parts": "1",
            "_CUDA_VISIBLE_DEVICES": "0" if has_cuda else "",
            "is_half": "True" if use_half else "False",
            "version": version_tag,
            "bert_pretrained_dir": str(bert_dir),
            "cnhubert_base_dir": str(hubert_dir),
            "sv_path": str(sv_ckpt),
            "pretrained_s2G": str(pretrained_s2G),
            "s2config_path": s2_cfg_rel,
            "TORCH_FORCE_NO_WEIGHTS_ONLY_LOAD": "1",
            "PYTHONUNBUFFERED": "1",
            "PYTHONPATH": str(root) + os.pathsep + str(root / "GPT_SoVITS"),
        })
        start_ts = time.time()

        print(f"[{lang}] [1/5] 正在提取文本音素与 BERT 特征…", flush=True)
        _run([python_bin, "-s", str(prep_dir / "1-get-text.py")], cwd=root, env=env)
        text_rows = _merge_text_parts(opt_dir, 1)

        print(f"[{lang}] [2/5] 正在提取 HuBERT 与 32kHz 音频特征（共 {text_rows} 条）…", flush=True)
        _run([python_bin, "-s", str(prep_dir / "2-get-hubert-wav32k.py")], cwd=root, env=env)

        sv_script = prep_dir / "2-get-sv.py"
        if "Pro" in version_tag and sv_script.is_file():
            print(f"[{lang}] [3/5] 正在提取 {version_tag} 说话人声纹特征（SV）…", flush=True)
            _run([python_bin, "-s", str(sv_script)], cwd=root, env=env)

        print(f"[{lang}] [4/5] 正在提取语义 Token…", flush=True)
        _run([python_bin, "-s", str(prep_dir / "3-get-semantic.py")], cwd=root, env=env)
        sem_rows = _merge_semantic_parts(opt_dir, 1)

        # Compute adaptive batch size & gradient checkpointing from real total/free VRAM and RAM
        # so 4-6GB laptops never OOM while 12-24GB desktops train at full speed.
        effective_vram = min(vram_gb, free_vram_gb + 1.0) if free_vram_gb > 0 else vram_gb
        use_grad_ckpt = False
        if not has_cuda:
            base_bs = 1 if ram_gb < 12.0 else 2
        elif effective_vram < 6.0:
            base_bs = 2
            use_grad_ckpt = True
        elif effective_vram < 9.5:
            base_bs = 4 if use_half else 2
        elif effective_vram < 14.5:
            base_bs = 6 if use_half else 4
        else:
            base_bs = 8
        safe_bs = max(1, min(base_bs, max(1, sem_rows // 2)))

        # Step 5A: Fine-tune SoVITS
        s2_train_script = root / "GPT_SoVITS" / "s2_train.py"
        if s2_train_script.is_file():
            print(f"[{lang}] [5/5] 正在微调 SoVITS 模型（{sovits_epochs} 轮，batch_size={safe_bs}）…", flush=True)
            s2_data = json.loads(s2_cfg_abs.read_text(encoding="utf-8"))
            s2_dir = str(opt_dir)
            (opt_dir / f"logs_s2_{version_tag}").mkdir(parents=True, exist_ok=True)
            s2_data["train"]["fp16_run"] = bool(use_half)
            s2_data["train"]["batch_size"] = safe_bs
            s2_data["train"]["epochs"] = sovits_epochs
            s2_data["train"]["text_low_lr_rate"] = 0.4
            s2_data["train"]["pretrained_s2G"] = str(pretrained_s2G)
            s2_data["train"]["pretrained_s2D"] = str(pretrained_s2D)
            s2_data["train"]["if_save_latest"] = True
            s2_data["train"]["if_save_every_weights"] = True
            s2_data["train"]["save_every_epoch"] = sovits_epochs
            s2_data["train"]["gpu_numbers"] = "0" if has_cuda else ""
            s2_data["train"]["grad_ckpt"] = use_grad_ckpt
            s2_data["train"]["lora_rank"] = 32
            s2_data["model"]["version"] = version_tag
            s2_data["data"]["exp_dir"] = s2_dir
            s2_data["s2_ckpt_dir"] = s2_dir
            s2_data["save_weight_dir"] = str(sovits_weight_dir)
            s2_data["name"] = lang_exp
            s2_data["version"] = version_tag
            tmp_s2_path = tmp_dir / f"aurapet_s2_{lang_exp}.json"
            tmp_s2_path.write_text(json.dumps(s2_data, ensure_ascii=False, indent=2), encoding="utf-8")
            _run([python_bin, "-s", str(s2_train_script), "--config", str(tmp_s2_path)], cwd=root, env=env)

        # Step 5B: Fine-tune GPT (s1)
        s1_train_script = root / "GPT_SoVITS" / "s1_train.py"
        if s1_train_script.is_file():
            print(f"[{lang}] [5/5] 正在微调 GPT 模型（{gpt_epochs} 轮，batch_size={safe_bs}）…", flush=True)
            s1_out_dir = opt_dir / f"logs_s1_{version_tag}"
            s1_out_dir.mkdir(parents=True, exist_ok=True)
            tmp_s1_path = tmp_dir / f"aurapet_s1_{lang_exp}.yaml"
            # Generate tmp_s1.yaml using the venv's PyYAML so host Python needs zero third-party packages.
            gen_s1_code = (
                "import json, sys, yaml\n"
                "cfg_in, cfg_out, overrides_json = sys.argv[1], sys.argv[2], sys.argv[3]\n"
                "with open(cfg_in, 'r', encoding='utf-8') as f:\n"
                "    data = yaml.load(f, Loader=yaml.FullLoader)\n"
                "ov = json.loads(overrides_json)\n"
                "data['train']['batch_size'] = ov['batch_size']\n"
                "data['train']['epochs'] = ov['epochs']\n"
                "data['train']['precision'] = ov['precision']\n"
                "data['train']['save_every_n_epoch'] = ov['save_every_n_epoch']\n"
                "data['train']['if_save_every_weights'] = True\n"
                "data['train']['if_save_latest'] = True\n"
                "data['train']['if_dpo'] = False\n"
                "data['train']['half_weights_save_dir'] = ov['half_weights_save_dir']\n"
                "data['train']['exp_name'] = ov['exp_name']\n"
                "data['pretrained_s1'] = ov['pretrained_s1']\n"
                "data['train_semantic_path'] = ov['train_semantic_path']\n"
                "data['train_phoneme_path'] = ov['train_phoneme_path']\n"
                "data['output_dir'] = ov['output_dir']\n"
                "if ov['num_workers'] is not None:\n"
                "    data.setdefault('data', {})['num_workers'] = ov['num_workers']\n"
                "with open(cfg_out, 'w', encoding='utf-8') as f:\n"
                "    yaml.dump(data, f, default_flow_style=False, allow_unicode=True)\n"
            )
            s1_overrides = json.dumps({
                "batch_size": safe_bs,
                "epochs": gpt_epochs,
                "precision": "16-mixed" if use_half else "32",
                "save_every_n_epoch": gpt_epochs,
                "half_weights_save_dir": str(gpt_weight_dir),
                "exp_name": lang_exp,
                "pretrained_s1": str(pretrained_s1),
                "train_semantic_path": str(opt_dir / "6-name2semantic.tsv"),
                "train_phoneme_path": str(opt_dir / "2-name2text.txt"),
                "output_dir": str(s1_out_dir),
                "num_workers": num_workers,
            })
            _run([python_bin, "-c", gen_s1_code, str(s1_cfg_abs), str(tmp_s1_path), s1_overrides], cwd=root, env=env)
            s1_env = env.copy()
            s1_env["hz"] = "25hz"
            _run([python_bin, "-s", str(s1_train_script), "--config_file", str(tmp_s1_path)], cwd=root, env=s1_env)

        gpt_ckpt = _latest_matching(gpt_weight_dir, f"{lang_exp}*.ckpt", start_ts)
        sovits_pth = _latest_matching(sovits_weight_dir, f"{lang_exp}*.pth", start_ts)
        if gpt_ckpt or sovits_pth:
            weights[lang] = {"gpt": gpt_ckpt, "sovits": sovits_pth}
            print(f"[{lang}] 微调训练完成，已生成权重并自动绑定到角色音色。", flush=True)
        else:
            print(f"[{lang}] 预处理已完成（logs/{lang_exp}），未检测到新生成的权重文件。", flush=True)
    return weights


def main():
    parser = argparse.ArgumentParser(description="AuraPet GPT-SoVITS v2Pro / v2ProPlus 语料导出与本机训练桥接")
    parser.add_argument("--database", type=Path, required=True)
    parser.add_argument("--role", required=True)
    parser.add_argument("--job", type=Path, required=True)
    parser.add_argument("--variant", choices=("v2ProPlus", "v2Pro"), default="v2ProPlus")
    parser.add_argument("--gsv-root", default="")
    parser.add_argument("--device", choices=("auto", "cpu"), default="auto")
    parser.add_argument("--gpt-epochs", type=int, default=15)
    parser.add_argument("--sovits-epochs", type=int, default=8)
    args = parser.parse_args()

    dest = args.job.resolve()
    dest.mkdir(parents=True, exist_ok=False)
    exp_name, lists, refs = _export_dataset(args.database, args.role, dest, args.variant)
    weights = _try_local_gsv_train(
        args.gsv_root.strip(), args.variant, args.device, exp_name, lists, args.gpt_epochs, args.sovits_epochs
    )

    result = {
        "backend": "gpt_sovits_v2pro",
        "variant": args.variant,
        "languages": list(lists.keys()),
        "lists": lists,
        "refs": refs,
        "weights": weights,
        "finish": int(time.time()),
    }
    (dest / "gptsovits_result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    (dest / "completed.json").write_text(json.dumps({"languages": list(lists.keys()), "finish": int(time.time())}), encoding="utf-8")
    print(f"GPT-SoVITS ({args.variant}) 任务已完成，输出目录：{dest}", flush=True)


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, _interrupted)
    signal.signal(signal.SIGINT, _interrupted)
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except Exception as exc:
        print(f"GPT-SoVITS 任务未完成：{exc}", file=sys.stderr, flush=True)
        sys.exit(1)
