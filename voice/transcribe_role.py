#!/usr/bin/env python3
"""Cross-platform (macOS + Windows) multi-engine ASR transcription for AuraPet role voice corpora.

Supported engines:
  - sensevoice : SenseVoiceSmall (int8 ONNX via sherpa-onnx, ~228 MB, fast on CPU, zh/ja/en/ko/yue)
  - whisper    : Whisper large-v3-turbo (CTranslate2 via faster-whisper, ~1.5 GB, CUDA/CPU, high accuracy)
  - cloud      : OpenAI-compatible /v1/audio/transcriptions endpoint (0 MB local, can reuse chat API)
"""

import argparse
from contextlib import closing
import io
import json
import os
from pathlib import Path
import re
import shutil
import signal
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
import urllib.error
import urllib.parse
import urllib.request
import uuid
import wave

AUDIO_KEY = re.compile(r"voice/corpus/(zh|ja|en)/([0-9]{3})\.wav")
SENSEVOICE_TAG_RE = re.compile(r"<\|([^|]+)\|>")
SENSEVOICE_DIRNAME = "sensevoice-int8-2024-07-17"
SENSEVOICE_HF_REPO = "csukuangfj/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-2024-07-17"
SENSEVOICE_DEPS = ("sherpa-onnx", "numpy")
WHISPER_DEPS = ("faster-whisper", "huggingface-hub")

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


def _run(command, env=None, allow_fail=False):
    global _child
    kwargs = {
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
    with subprocess.Popen([str(arg) for arg in command], **kwargs) as proc:
        _child = proc
        for line in proc.stdout:
            print(line, end="", flush=True)
        code = proc.wait()
        _child = None
        if code != 0 and not allow_fail:
            raise RuntimeError(f"子进程退出异常（错误码 {code}）。")
        return code


def _venv_python(venv_dir):
    if os.name == "nt":
        return venv_dir / "Scripts" / "python.exe"
    return venv_dir / "bin" / "python"


def _find_curl():
    if sys.platform == "darwin" and Path("/usr/bin/curl").is_file():
        return "/usr/bin/curl"
    return shutil.which("curl") or shutil.which("curl.exe")


def _probe_host_reachable(host, timeout=4.0):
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
        req = urllib.request.Request(url, method="HEAD", headers={"User-Agent": "AuraPet-ASR/1.0"})
        with urllib.request.urlopen(req, timeout=timeout):
            return True
    except Exception:
        return False


def _select_hf_host():
    existing = os.environ.get("HF_ENDPOINT", "").strip()
    if existing:
        parsed = urllib.parse.urlsplit(existing)
        if parsed.netloc:
            return parsed.netloc
    if _probe_host_reachable("huggingface.co", timeout=3.5):
        return "huggingface.co"
    print("检测到直连 huggingface.co 较慢或不可达，自动切换至镜像源 hf-mirror.com …", flush=True)
    return "hf-mirror.com"


def _download_with_fallback(urls, dest_path, label):
    dest_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = dest_path.with_suffix(dest_path.suffix + ".part")
    curl = _find_curl()
    last_error = None

    for idx, url in enumerate(urls):
        if tmp_path.exists():
            tmp_path.unlink(missing_ok=True)
        host = urllib.parse.urlsplit(url).netloc
        print(f"正在下载 {label}（来源：{host}）…", flush=True)
        try:
            if curl:
                code = _run(
                    [curl, "-L", "--fail", "--retry", "3", "--connect-timeout", "15",
                     "--progress-bar", "-o", str(tmp_path), url],
                    allow_fail=True,
                )
                if code == 0 and tmp_path.is_file() and tmp_path.stat().st_size > 0:
                    tmp_path.replace(dest_path)
                    return
                last_error = RuntimeError(f"curl 下载失败（错误码 {code}）")
            else:
                req = urllib.request.Request(url, headers={"User-Agent": "AuraPet-ASR/1.0"})
                with urllib.request.urlopen(req, timeout=60) as resp, open(tmp_path, "wb") as out:
                    total = int(resp.headers.get("Content-Length") or 0)
                    done = 0
                    last_pct = -10
                    while True:
                        chunk = resp.read(256 * 1024)
                        if not chunk:
                            break
                        out.write(chunk)
                        done += len(chunk)
                        if total > 0:
                            pct = int(done * 100 / total)
                            if pct >= last_pct + 10:
                                last_pct = pct
                                print(f"下载进度：{pct}%（{done // (1024 * 1024)} / {total // (1024 * 1024)} MB）", flush=True)
                if tmp_path.is_file() and tmp_path.stat().st_size > 0:
                    tmp_path.replace(dest_path)
                    return
                last_error = RuntimeError("下载文件为空")
        except Exception as exc:
            last_error = exc
        if idx + 1 < len(urls):
            print("当前下载源失败，自动尝试备用镜像源…", flush=True)

    tmp_path.unlink(missing_ok=True)
    raise RuntimeError(f"下载 {label} 失败：{last_error}")


def _ensure_venv(cache_dir, name, deps):
    venv_dir = cache_dir / name
    python_bin = _venv_python(venv_dir)
    stamp = cache_dir / f"{name}.deps.txt"
    fingerprint = "\n".join(deps)
    if python_bin.is_file() and stamp.is_file() and stamp.read_text(encoding="utf-8") == fingerprint:
        return python_bin

    cache_dir.mkdir(parents=True, exist_ok=True)
    print(f"首次使用该离线识别引擎，正在初始化隔离 Python 环境（{', '.join(deps)}）…", flush=True)
    env = os.environ.copy()
    env.setdefault("PIP_DISABLE_PIP_VERSION_CHECK", "1")
    env.setdefault("PYTHONUNBUFFERED", "1")

    uv = shutil.which("uv")
    if not uv:
        local_uv = Path.home() / ".local" / "bin" / ("uv.exe" if os.name == "nt" else "uv")
        if local_uv.is_file():
            uv = str(local_uv)

    pypi_mirrors = [
        [],
        ["-i", _build_url("https", "pypi.tuna.tsinghua.edu.cn", "/simple")],
    ]

    if uv:
        if not python_bin.is_file():
            py_target = "3.11" if sys.version_info >= (3, 13) else sys.executable
            if _run([uv, "venv", "--python", py_target, venv_dir], env=env, allow_fail=True) != 0:
                _run([uv, "venv", "--python", sys.executable, venv_dir], env=env)
        installed = False
        for extra in pypi_mirrors:
            if _run([uv, "pip", "install", "--python", python_bin, *extra, *deps], env=env, allow_fail=True) == 0:
                installed = True
                break
        if not installed:
            raise RuntimeError("通过 uv 安装识别依赖失败，请检查网络连接。")
    else:
        if not python_bin.is_file():
            code = _run([sys.executable, "-m", "venv", venv_dir], env=env, allow_fail=True)
            if code != 0 or not python_bin.is_file():
                # Embedded Python builds may omit ensurepip; fall back to --without-pip + get-pip.py.
                shutil.rmtree(venv_dir, ignore_errors=True)
                _run([sys.executable, "-m", "venv", "--without-pip", venv_dir], env=env)
                get_pip = cache_dir / "get-pip.py"
                if not get_pip.is_file():
                    _download_with_fallback(
                        [_build_url("https", "bootstrap.pypa.io", "/get-pip.py")],
                        get_pip,
                        "pip 引导脚本",
                    )
                _run([python_bin, str(get_pip)], env=env)

        # Ensure pip is modern enough for arm64 wheels (macOS system Python 3.9 ships pip 21.2).
        _run([python_bin, "-m", "pip", "install", "--upgrade", "pip"], env=env, allow_fail=True)
        installed = False
        for extra in pypi_mirrors:
            if _run([python_bin, "-m", "pip", "install", *extra, *deps], env=env, allow_fail=True) == 0:
                installed = True
                break
        if not installed:
            raise RuntimeError("安装离线语音识别依赖失败，请检查网络连接或稍后重试。")

    stamp.write_text(fingerprint, encoding="utf-8")
    return python_bin


def _ensure_sensevoice_model(cache_dir):
    model_dir = cache_dir / "models" / SENSEVOICE_DIRNAME
    model_onnx = model_dir / "model.int8.onnx"
    tokens_txt = model_dir / "tokens.txt"
    if model_onnx.is_file() and model_onnx.stat().st_size > 50_000_000 and tokens_txt.is_file():
        return model_dir

    primary_host = _select_hf_host()
    hosts = [primary_host, "hf-mirror.com" if primary_host == "huggingface.co" else "huggingface.co"]

    if not (tokens_txt.is_file() and tokens_txt.stat().st_size > 1000):
        token_urls = [
            _build_url("https", h, f"/{SENSEVOICE_HF_REPO}/resolve/main/tokens.txt")
            for h in hosts
        ]
        _download_with_fallback(token_urls, tokens_txt, "SenseVoiceSmall 词表（tokens.txt）")

    if not (model_onnx.is_file() and model_onnx.stat().st_size > 50_000_000):
        onnx_urls = [
            _build_url("https", h, f"/{SENSEVOICE_HF_REPO}/resolve/main/model.int8.onnx")
            for h in hosts
        ]
        _download_with_fallback(onnx_urls, model_onnx, "SenseVoiceSmall int8 ONNX 模型（约 228 MB）")

    if not (model_onnx.is_file() and tokens_txt.is_file()):
        raise RuntimeError("SenseVoiceSmall 模型文件不完整，请重试。")
    return model_dir


def _whisper_local_dir(cache_dir, model_name):
    safe = re.sub(r"[^A-Za-z0-9._-]+", "_", model_name).strip("_") or "large-v3-turbo"
    return cache_dir / "models" / "faster-whisper" / safe


def _whisper_model_ready(cache_dir, model_name):
    local_dir = _whisper_local_dir(cache_dir, model_name)
    if (local_dir / "model.bin").is_file() and (local_dir / "model.bin").stat().st_size > 50_000_000:
        return local_dir
    fw_root = cache_dir / "models" / "faster-whisper"
    if fw_root.is_dir():
        for model_bin in fw_root.rglob("model.bin"):
            if model_bin.is_file() and model_bin.stat().st_size > 50_000_000:
                if (model_bin.parent / "config.json").is_file():
                    return model_bin.parent
    return None


def _is_engine_installed(cache_dir, engine, whisper_model):
    if engine == "sensevoice":
        venv_dir = cache_dir / "sensevoice-venv"
        py_bin = _venv_python(venv_dir)
        stamp = cache_dir / "sensevoice-venv.deps.txt"
        model_dir = cache_dir / "models" / SENSEVOICE_DIRNAME
        return (
            py_bin.is_file()
            and stamp.is_file()
            and stamp.read_text(encoding="utf-8") == "\n".join(SENSEVOICE_DEPS)
            and (model_dir / "model.int8.onnx").is_file()
            and (model_dir / "model.int8.onnx").stat().st_size > 50_000_000
            and (model_dir / "tokens.txt").is_file()
        )
    if engine == "whisper":
        venv_dir = cache_dir / "whisper-venv"
        py_bin = _venv_python(venv_dir)
        stamp = cache_dir / "whisper-venv.deps.txt"
        return (
            py_bin.is_file()
            and stamp.is_file()
            and stamp.read_text(encoding="utf-8") == "\n".join(WHISPER_DEPS)
            and _whisper_model_ready(cache_dir, whisper_model) is not None
        )
    return True


def _ensure_whisper_model(python_bin, cache_dir, model_name):
    existing = _whisper_model_ready(cache_dir, model_name)
    if existing is not None:
        print(f"已检测到本地 Whisper {model_name} 模型：{existing}", flush=True)
        return existing

    target_dir = _whisper_local_dir(cache_dir, model_name)
    target_dir.mkdir(parents=True, exist_ok=True)
    primary_host = _select_hf_host()
    hosts = [primary_host, "hf-mirror.com" if primary_host == "huggingface.co" else "huggingface.co"]
    dl_code = (
        "import sys\n"
        "from faster_whisper import download_model\n"
        "model_name, out_dir = sys.argv[1], sys.argv[2]\n"
        "path = download_model(model_name, output_dir=out_dir)\n"
        "print('Whisper 模型已就绪：', path, flush=True)\n"
    )
    last_err = None
    for idx, host in enumerate(hosts):
        env = os.environ.copy()
        env["HF_HUB_DISABLE_TELEMETRY"] = "1"
        env["HF_HOME"] = str(cache_dir / "hf")
        env["HF_ENDPOINT"] = _build_url("https", host, "")
        print(f"正在下载 Whisper {model_name} 离线模型权重（来源：{host}，约 1.5GB，支持断点续传）…", flush=True)
        code = _run([python_bin, "-c", dl_code, model_name, str(target_dir)], env=env, allow_fail=True)
        if code == 0 and _whisper_model_ready(cache_dir, model_name) is not None:
            return _whisper_model_ready(cache_dir, model_name)
        last_err = f"下载退出码 {code}"
        if idx + 1 < len(hosts):
            print("当前镜像下载失败，自动切换备用镜像源重试…", flush=True)
    raise RuntimeError(f"下载 Whisper {model_name} 模型失败（{last_err}），请检查网络后重试。")


def _wav_duration(raw_bytes):
    try:
        with wave.open(io.BytesIO(raw_bytes), "rb") as w:
            rate = w.getframerate()
            return w.getnframes() / rate if rate > 0 else 0.0
    except wave.Error:
        return 0.0


def _load_records(database, role_id, only_missing):
    uri = database.resolve().as_uri() + "?mode=ro"
    items = []
    with closing(sqlite3.connect(uri, uri=True, timeout=5)) as conn:
        row = conn.execute("SELECT transcripts, corpus FROM role_share WHERE role_id=?", (role_id,)).fetchone()
        if row is None:
            raise ValueError("当前角色还没有导入训练录音。")
        transcripts = json.loads(row[0] or "{}")
        corpus_names = json.loads(row[1] or "{}")
        cursor = conn.execute(
            "SELECT path, bytes FROM role_share_files WHERE role_id=? AND path LIKE 'voice/corpus/%' ORDER BY path",
            (role_id,),
        )
        for path, raw in cursor:
            match = AUDIO_KEY.fullmatch(path)
            if match is None:
                continue
            slot_lang = match.group(1)
            existing = transcripts.get(path, "")
            if only_missing and isinstance(existing, str) and existing.strip():
                continue
            items.append({
                "path": path,
                "name": corpus_names.get(path, Path(path).name),
                "slot_lang": slot_lang,
                "bytes": raw,
                "duration": _wav_duration(raw),
            })
    return items


def _clean_sensevoice_text(raw_text):
    detected = ""
    for tag in SENSEVOICE_TAG_RE.findall(raw_text):
        low = tag.strip().lower()
        if low in {"zh", "en", "ja", "ko", "yue"}:
            detected = low
    cleaned = SENSEVOICE_TAG_RE.sub("", raw_text).strip()
    return cleaned, detected


def _post_cloud_clip(api_url, api_key, api_model, item, response_format):
    boundary = f"----AuraPetBoundary{uuid.uuid4().hex}"
    body = bytearray()

    def add_field(name, value):
        body.extend(f"--{boundary}\r\n".encode("ascii"))
        body.extend(f'Content-Disposition: form-data; name="{name}"\r\n\r\n'.encode("utf-8"))
        body.extend(f"{value}\r\n".encode("utf-8"))

    add_field("model", api_model)
    add_field("response_format", response_format)
    body.extend(f"--{boundary}\r\n".encode("ascii"))
    safe_name = re.sub(r'[^A-Za-z0-9._-]', "_", item["name"]) or "clip.wav"
    body.extend(
        f'Content-Disposition: form-data; name="file"; filename="{safe_name}"\r\n'
        f"Content-Type: audio/wav\r\n\r\n".encode("utf-8")
    )
    body.extend(item["bytes"])
    body.extend(f"\r\n--{boundary}--\r\n".encode("ascii"))

    headers = {
        "Content-Type": f"multipart/form-data; boundary={boundary}",
        "Accept": "application/json",
        "User-Agent": "AuraPet-ASR/1.0",
    }
    if api_key:
        headers["Authorization"] = f"Bearer {api_key}"

    req = urllib.request.Request(api_url, data=bytes(body), headers=headers, method="POST")
    with urllib.request.urlopen(req, timeout=60) as resp:
        return json.loads(resp.read().decode("utf-8", errors="replace"))


def _transcribe_cloud(items, api_url, api_key, api_model):
    if not api_url:
        raise ValueError("未配置云端转写 API 地址。")
    results = []
    failed = []
    total = len(items)
    response_format = "verbose_json"
    for idx, item in enumerate(items, 1):
        print(f"[{idx}/{total}] 云端识别：{item['name']} …", flush=True)
        try:
            try:
                parsed = _post_cloud_clip(api_url, api_key, api_model, item, response_format)
            except urllib.error.HTTPError as exc:
                if exc.code in {400, 422} and response_format == "verbose_json":
                    response_format = "json"
                    parsed = _post_cloud_clip(api_url, api_key, api_model, item, response_format)
                else:
                    raise
            text = (parsed.get("text") or "").strip()
            detected = (parsed.get("language") or "").strip().lower()
            warning = ""
            if not text:
                warning = "未识别出有效人声（可能为静音或纯音效）"
            results.append({
                "path": item["path"],
                "name": item["name"],
                "text": text,
                "detected_language": detected,
                "duration": round(item["duration"], 2),
                "warning": warning,
            })
        except urllib.error.HTTPError as exc:
            detail = exc.read().decode("utf-8", errors="replace")[:260]
            msg = f"HTTP {exc.code}: {detail}"
            print(f"  ⚠ 识别失败：{msg}", flush=True)
            failed.append({"path": item["path"], "name": item["name"], "error": msg})
            if exc.code in {401, 403, 404}:
                raise RuntimeError(
                    f"云端转写接口不可用（HTTP {exc.code}），请检查 API 地址、密钥，"
                    "或确认该服务商支持 /audio/transcriptions（纯文本模型如 DeepSeek 官方接口不支持语音转写）。"
                ) from exc
        except Exception as exc:
            msg = str(exc)
            print(f"  ⚠ 识别失败：{msg}", flush=True)
            failed.append({"path": item["path"], "name": item["name"], "error": msg})
    return results, failed


def _decode_wav_16k_mono(file_path, np):
    """Load any WAV (8/16/24/32-bit PCM, IEEE float, stereo) into 16kHz mono float32."""
    def _read_pcm(path):
        with wave.open(str(path), "rb") as w:
            sr = w.getframerate()
            ch = w.getnchannels()
            sw = w.getsampwidth()
            frames = w.readframes(w.getnframes())
        if sw == 2:
            samples = np.frombuffer(frames, dtype="<i2").astype(np.float32) / 32768.0
        elif sw == 3:
            raw = np.frombuffer(frames, dtype=np.uint8).reshape(-1, 3)
            padded = np.zeros((raw.shape[0], 4), dtype=np.uint8)
            padded[:, 1:4] = raw
            samples = padded.view("<i4").reshape(-1).astype(np.float32) / 2147483648.0
        elif sw == 4:
            samples = np.frombuffer(frames, dtype="<i4").astype(np.float32) / 2147483648.0
        elif sw == 1:
            samples = (np.frombuffer(frames, dtype=np.uint8).astype(np.float32) - 128.0) / 128.0
        else:
            raise ValueError(f"不支持的采样位深：{sw * 8}-bit")
        if ch > 1:
            samples = samples.reshape(-1, ch).mean(axis=1)
        if sr != 16000 and samples.size > 0:
            target_len = max(1, int(round(samples.size * 16000.0 / sr)))
            x_old = np.linspace(0.0, 1.0, samples.size, endpoint=False)
            x_new = np.linspace(0.0, 1.0, target_len, endpoint=False)
            samples = np.interp(x_new, x_old, samples).astype(np.float32)
            sr = 16000
        return sr, samples

    try:
        return _read_pcm(file_path)
    except Exception:
        if sys.platform == "darwin" and Path("/usr/bin/afconvert").is_file():
            with TemporaryDirectory(prefix="aurapet-wav-") as tmp:
                converted = Path(tmp) / "mono16k.wav"
                subprocess.run(
                    ["/usr/bin/afconvert", "-f", "WAVE", "-d", "LEI16@16000", "-c", "1", str(file_path), str(converted)],
                    check=True, timeout=20, stdin=subprocess.DEVNULL,
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                )
                return _read_pcm(converted)
        raise


def _run_worker_sensevoice(manifest_path, output_path, model_dir):
    import numpy as np
    import sherpa_onnx

    items = json.loads(Path(manifest_path).read_text(encoding="utf-8"))
    model_root = Path(model_dir)
    # Use half of logical cores (clamped 1..6) so desktop pet & OS stay responsive during ASR.
    threads = max(1, min(6, (os.cpu_count() or 2) // 2))
    print(f"正在加载 SenseVoiceSmall ONNX 模型（{threads} 线程）…", flush=True)
    recognizer = sherpa_onnx.OfflineRecognizer.from_sense_voice(
        model=str(model_root / "model.int8.onnx"),
        tokens=str(model_root / "tokens.txt"),
        num_threads=threads,
        use_itn=True,
        language="auto",
    )

    results = []
    failed = []
    total = len(items)
    for idx, item in enumerate(items, 1):
        print(f"[{idx}/{total}] SenseVoice 识别：{item['name']} …", flush=True)
        try:
            sr, samples = _decode_wav_16k_mono(item["file"], np)
            stream = recognizer.create_stream()
            stream.accept_waveform(sr, samples)
            recognizer.decode_stream(stream)
            raw_text = stream.result.text or ""
            text, detected = _clean_sensevoice_text(raw_text)
            if not detected and getattr(stream.result, "lang", ""):
                detected = str(stream.result.lang).strip().lower().strip("<|>")
            warning = ""
            if not text:
                warning = "未识别出有效人声（可能为静音或纯音效）"
            results.append({
                "path": item["path"],
                "name": item["name"],
                "text": text,
                "detected_language": detected,
                "duration": item["duration"],
                "warning": warning,
            })
        except Exception as exc:
            print(f"  ⚠ 识别失败：{exc}", flush=True)
            failed.append({"path": item["path"], "name": item["name"], "error": str(exc)})

    Path(output_path).write_text(
        json.dumps({"ok": True, "engine": "sensevoice", "results": results, "failed": failed}, ensure_ascii=False),
        encoding="utf-8",
    )


def _run_worker_whisper(manifest_path, output_path, model_name, cache_dir):
    import numpy as np
    from faster_whisper import WhisperModel

    items = json.loads(Path(manifest_path).read_text(encoding="utf-8"))
    cache_path = Path(cache_dir)
    download_root = str(cache_path / "models" / "faster-whisper")
    local_dir = _whisper_model_ready(cache_path, model_name)
    model_source = str(local_dir) if local_dir is not None else model_name
    local_only = local_dir is not None

    cpu_threads = max(1, min(6, (os.cpu_count() or 2) // 2))
    device = "cpu"
    compute_type = "int8"
    if os.name == "nt":
        try:
            import ctranslate2
            if ctranslate2.get_cuda_device_count() > 0:
                device = "cuda"
                # Prefer int8_float16 on lower-VRAM GPUs (< 5GB free) to prevent OOM
                compute_type = "float16"
                smi = shutil.which("nvidia-smi")
                if smi:
                    try:
                        free_mb = int(
                            subprocess.check_output(
                                [smi, "--query-gpu=memory.free", "--format=csv,noheader,nounits"],
                                stderr=subprocess.DEVNULL, text=True, timeout=4,
                            ).strip().splitlines()[0]
                        )
                        if free_mb < 5000:
                            compute_type = "int8_float16"
                    except Exception:
                        pass
        except Exception:
            pass

    print(
        f"正在加载 Whisper 模型 {model_name}（{device}/{compute_type}"
        f"{'，本地离线权重' if local_only else '，首次需自动下载权重'}）…",
        flush=True,
    )
    try:
        model = WhisperModel(
            model_source, device=device, compute_type=compute_type,
            cpu_threads=cpu_threads,
            download_root=download_root, local_files_only=local_only,
        )
    except Exception as exc:
        if device == "cuda":
            print(f"提示：CUDA 加速加载失败（{exc}），自动降级为 CPU int8 模式（{cpu_threads} 线程）继续识别…", flush=True)
            device = "cpu"
            compute_type = "int8"
            model = WhisperModel(
                model_source, device=device, compute_type=compute_type,
                cpu_threads=cpu_threads,
                download_root=download_root, local_files_only=local_only,
            )
        else:
            raise

    results = []
    failed = []
    total = len(items)
    for idx, item in enumerate(items, 1):
        print(f"[{idx}/{total}] Whisper 识别：{item['name']} …", flush=True)
        try:
            _, samples = _decode_wav_16k_mono(item["file"], np)
            if samples.size == 0:
                text = ""
                detected = ""
            else:
                segments, info = model.transcribe(samples, vad_filter=True, beam_size=3)
                parts = [seg.text.strip() for seg in segments if seg.text and seg.text.strip()]
                text = " ".join(parts).strip()
                detected = (getattr(info, "language", "") or "").strip().lower()
            warning = ""
            if not text:
                warning = "未识别出有效人声（可能为静音或纯音效）"
            results.append({
                "path": item["path"],
                "name": item["name"],
                "text": text,
                "detected_language": detected,
                "duration": item["duration"],
                "warning": warning,
            })
        except Exception as exc:
            print(f"  ⚠ 识别失败：{exc}", flush=True)
            failed.append({"path": item["path"], "name": item["name"], "error": str(exc)})

    Path(output_path).write_text(
        json.dumps({"ok": True, "engine": "whisper", "results": results, "failed": failed}, ensure_ascii=False),
        encoding="utf-8",
    )


def main():
    parser = argparse.ArgumentParser(description="AuraPet 跨平台多引擎角色语音自动转写")
    parser.add_argument("--worker", choices=("sensevoice", "whisper"))
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--model-dir", type=Path)
    parser.add_argument("--database", type=Path)
    parser.add_argument("--role")
    parser.add_argument("--engine", choices=("sensevoice", "whisper", "cloud"), default="sensevoice")
    parser.add_argument("--cache", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--status", action="store_true")
    parser.add_argument("--install-only", action="store_true")
    parser.add_argument("--only-missing", action="store_true")
    parser.add_argument("--api-url", default="")
    parser.add_argument("--api-model", default="whisper-1")
    parser.add_argument("--whisper-model", default="large-v3-turbo")
    args = parser.parse_args()

    if args.worker == "sensevoice":
        _run_worker_sensevoice(args.manifest, args.output, args.model_dir)
        return
    if args.worker == "whisper":
        _run_worker_whisper(args.manifest, args.output, args.whisper_model, args.cache)
        return

    cache_dir = (
        args.cache or (args.database.parent / "voice-asr" / "runtime" if args.database else Path.cwd() / "voice-asr" / "runtime")
    ).resolve()

    if args.status:
        installed = _is_engine_installed(cache_dir, args.engine, args.whisper_model)
        print(json.dumps({
            "engine": args.engine,
            "installed": installed,
            "cache": str(cache_dir),
        }, ensure_ascii=False), flush=True)
        return

    if args.install_only:
        if args.engine == "cloud":
            print("云端转写 API 无需本地安装。", flush=True)
            return
        if args.engine == "sensevoice":
            print("[1/2] 正在初始化 SenseVoiceSmall 隔离 Python 环境…", flush=True)
            _ensure_venv(cache_dir, "sensevoice-venv", SENSEVOICE_DEPS)
            print("[2/2] 正在下载 SenseVoiceSmall 本地离线模型…", flush=True)
            _ensure_sensevoice_model(cache_dir)
            print("SenseVoiceSmall 本地离线识别引擎安装完成！现在可以直接点击「自动识别台词」。", flush=True)
        else:
            print(f"[1/2] 正在初始化 Whisper ({args.whisper_model}) 隔离 Python 环境…", flush=True)
            python_bin = _ensure_venv(cache_dir, "whisper-venv", WHISPER_DEPS)
            print(f"[2/2] 正在下载 Whisper {args.whisper_model} 离线模型…", flush=True)
            _ensure_whisper_model(python_bin, cache_dir, args.whisper_model)
            print(f"Whisper {args.whisper_model} 本地离线识别引擎安装完成！现在可以直接点击「自动识别台词」。", flush=True)
        return

    if not args.database or not args.role or not args.output:
        raise ValueError("必须指定 --database、--role 和 --output。")

    items = _load_records(args.database, args.role, args.only_missing)
    if not items:
        print("没有需要识别的录音（所有录音均已有台词）。", flush=True)
        args.output.write_text(
            json.dumps({"ok": True, "engine": args.engine, "results": [], "failed": []}, ensure_ascii=False),
            encoding="utf-8",
        )
        return

    print(f"准备识别 {len(items)} 段录音（引擎：{args.engine}）…", flush=True)

    if args.engine == "cloud":
        api_key = os.environ.get("AURAPET_ASR_API_KEY", "").strip()
        results, failed = _transcribe_cloud(items, args.api_url.strip(), api_key, args.api_model.strip() or "whisper-1")
        args.output.write_text(
            json.dumps({"ok": True, "engine": "cloud", "results": results, "failed": failed}, ensure_ascii=False),
            encoding="utf-8",
        )
        print(f"云端识别完成：成功 {len(results)} 段，失败 {len(failed)} 段。", flush=True)
        return

    with TemporaryDirectory(prefix="aurapet-asr-") as tmp:
        tmp_dir = Path(tmp)
        manifest = []
        for idx, item in enumerate(items):
            wav_file = tmp_dir / f"{idx:03d}.wav"
            wav_file.write_bytes(item["bytes"])
            manifest.append({
                "path": item["path"],
                "name": item["name"],
                "slot_lang": item["slot_lang"],
                "duration": round(item["duration"], 2),
                "file": str(wav_file),
            })
        manifest_path = tmp_dir / "manifest.json"
        manifest_path.write_text(json.dumps(manifest, ensure_ascii=False), encoding="utf-8")

        if args.engine == "sensevoice":
            python_bin = _ensure_venv(cache_dir, "sensevoice-venv", SENSEVOICE_DEPS)
            model_dir = _ensure_sensevoice_model(cache_dir)
            _run([
                python_bin, "-u", str(Path(__file__).resolve()),
                "--worker", "sensevoice",
                "--manifest", str(manifest_path),
                "--model-dir", str(model_dir),
                "--output", str(args.output),
            ])
        else:
            python_bin = _ensure_venv(cache_dir, "whisper-venv", WHISPER_DEPS)
            _ensure_whisper_model(python_bin, cache_dir, args.whisper_model)
            hf_host = _select_hf_host()
            env = os.environ.copy()
            env.setdefault("HF_HUB_DISABLE_TELEMETRY", "1")
            env.setdefault("HF_HOME", str(cache_dir / "hf"))
            env.setdefault("HF_ENDPOINT", _build_url("https", hf_host, ""))
            _run([
                python_bin, "-u", str(Path(__file__).resolve()),
                "--worker", "whisper",
                "--manifest", str(manifest_path),
                "--whisper-model", args.whisper_model,
                "--cache", str(cache_dir),
                "--output", str(args.output),
            ], env=env)

    print("自动识别任务已完成。", flush=True)


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, _interrupted)
    signal.signal(signal.SIGINT, _interrupted)
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except Exception as exc:
        print(f"自动识别未完成：{exc}", file=sys.stderr, flush=True)
        sys.exit(1)
