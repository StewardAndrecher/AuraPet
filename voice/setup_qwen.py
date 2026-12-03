#!/usr/bin/env python3
"""Cross-platform (macOS + Windows + Linux) one-click installer & local server launcher for Qwen3-TTS 0.6B."""

import argparse
import hashlib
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

QWEN_HF_REPO = "Qwen/Qwen3-TTS-12Hz-0.6B-Base"
QWEN_GGUF_FILES = [
    (
        "d54dbaf10591421fa764ed630d764efa717ae40cd959bd48c66d4eb1af226426",
        "qwen-talker-0.6b-base-Q8_0.gguf",
        "Serveurperso/Qwen3-TTS-GGUF",
        "b7ee2e8c7459c3bea99da23e3d178125a7d1713c",
    ),
    (
        "1883beeed99348fc35e23dd225e9082f93f6f8c109330a33d935baa8acdbfd94",
        "qwen-tokenizer-12hz-Q8_0.gguf",
        "Serveurperso/Qwen3-TTS-GGUF",
        "b7ee2e8c7459c3bea99da23e3d178125a7d1713c",
    ),
]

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


def _venv_python(venv_dir):
    if os.name == "nt":
        return venv_dir / "Scripts" / "python.exe"
    return venv_dir / "bin" / "python"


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
        req = urllib.request.Request(url, method="HEAD", headers={"User-Agent": "AuraPet-Qwen/1.0"})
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
    if ("RTX 50" in gpu_name or "B100" in gpu_name or "B200" in gpu_name) and driver_ver >= (12, 8):
        return "cu128"
    if driver_ver >= (12, 6) and venv_py_minor >= 13:
        return "cu126"
    if driver_ver >= (12, 4):
        return "cu124"
    if driver_ver >= (12, 1):
        return "cu121"
    return "cu118"


def _probe_torch_spec(py_bin):
    code = (
        "import json\n"
        "out = {'torch': '', 'torchaudio': ''}\n"
        "try:\n"
        "    import torch\n"
        "    out['torch'] = torch.__version__\n"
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
        return {"torch": "", "torchaudio": ""}


def _resolve_variant(requested):
    if requested in ("gguf", "safetensors"):
        return requested
    if sys.platform == "darwin" and platform.machine() == "arm64":
        return "gguf"
    return "safetensors"


def _sha256_matches(path, expected):
    if not path.is_file() or path.stat().st_size == 0:
        return False
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest().lower() == expected.lower()


def _weights_present(install_dir, variant):
    if variant == "gguf":
        gguf_dir = install_dir / "gguf"
        return all(
            (gguf_dir / name).is_file() and (gguf_dir / name).stat().st_size > 0
            for _, name, _, _ in QWEN_GGUF_FILES
        )
    model_dir = install_dir / "Qwen3-TTS-12Hz-0.6B-Base"
    return (model_dir / "model.safetensors").is_file() and (model_dir / "model.safetensors").stat().st_size > 0


def _resolve_existing_venv_python(install_dir):
    for rel in (".venv", "venv", "runtime"):
        cand = _venv_python(install_dir / rel)
        if cand.is_file():
            return cand
        if rel == "runtime":
            mac_py = install_dir / rel / "bin" / "python3.12"
            if mac_py.is_file():
                return mac_py
    return _venv_python(install_dir / ".venv")


def _ensure_server_scripts(install_dir):
    script_dir = Path(__file__).resolve().parent
    for name in ("server.py", "metal_backend.py", "requirements.txt", "voices.example.json"):
        src = script_dir / name
        dst = install_dir / name
        if src.is_file() and src.resolve() != dst.resolve():
            shutil.copy2(src, dst)


def _find_uv():
    uv = shutil.which("uv")
    if uv:
        return uv
    local_uv = Path.home() / ".local" / "bin" / ("uv.exe" if os.name == "nt" else "uv")
    if local_uv.is_file():
        return str(local_uv)
    return None


def cmd_status(args):
    install_dir = args.install_dir.resolve()
    meta_path = install_dir / "installed.json"
    variant = _resolve_variant("auto")
    if meta_path.is_file():
        try:
            variant = _resolve_variant(json.loads(meta_path.read_text(encoding="utf-8")).get("variant", "auto"))
        except Exception:
            pass
    py_bin = _resolve_existing_venv_python(install_dir)
    installed = (
        (install_dir / "server.py").is_file()
        and py_bin.is_file()
        and _weights_present(install_dir, variant)
    )
    print(json.dumps({
        "installed": installed,
        "root": str(install_dir),
        "variant": variant,
        "python": str(py_bin) if py_bin.is_file() else "",
    }, ensure_ascii=False), flush=True)


def cmd_install(args):
    install_dir = args.install_dir.resolve()
    install_dir.mkdir(parents=True, exist_ok=True)
    variant = _resolve_variant(args.variant)

    env = os.environ.copy()
    env.setdefault("PIP_DISABLE_PIP_VERSION_CHECK", "1")
    env.setdefault("PYTHONUNBUFFERED", "1")

    print(f"[1/4] 正在准备 Qwen3-TTS 0.6B 运行脚本（模式：{variant}）…", flush=True)
    _ensure_server_scripts(install_dir)
    if not (install_dir / "server.py").is_file():
        raise RuntimeError("未找到 voice/server.py，无法完成 Qwen3-TTS 部署。")

    venv_dir = install_dir / ".venv"
    py_bin = _venv_python(venv_dir)
    uv = _find_uv()

    print("[2/4] 正在初始化隔离 Python 运行环境与依赖（首次需几分钟）…", flush=True)
    if not py_bin.is_file():
        if uv:
            py_target = "3.12" if sys.version_info >= (3, 13) else sys.executable
            if _run([uv, "venv", "--python", py_target, str(venv_dir)], env=env, allow_fail=True) != 0:
                _run([sys.executable, "-m", "venv", str(venv_dir)], env=env)
        else:
            _run([sys.executable, "-m", "venv", str(venv_dir)], env=env)

    pypi_mirrors = [[], ["-i", _build_url("https", "pypi.tuna.tsinghua.edu.cn", "/simple")]]

    def pip_install(pkgs, extra_args=None):
        extra_args = extra_args or []
        for mirror in pypi_mirrors:
            cmd = ([uv, "pip", "install", "--python", str(py_bin)] if uv else [str(py_bin), "-m", "pip", "install"])
            if _run([*cmd, *mirror, *extra_args, *pkgs], env=env, allow_fail=True) == 0:
                return
        raise RuntimeError(f"安装依赖失败：{', '.join(pkgs)}")

    if not uv:
        _run([str(py_bin), "-m", "pip", "install", "--upgrade", "pip"], env=env, allow_fail=True)

    venv_py_minor = sys.version_info.minor
    try:
        ver_out = subprocess.check_output(
            [str(py_bin), "-c", "import sys; print(sys.version_info.minor)"],
            stderr=subprocess.DEVNULL, text=True, timeout=10,
        ).strip()
        venv_py_minor = int(ver_out)
    except Exception:
        pass

    has_cuda = False
    if variant == "gguf":
        print("正在安装 Apple Silicon Metal 推理依赖（numpy / qwentts-cpp-python）…", flush=True)
        pip_install(["numpy", "qwentts-cpp-python", "huggingface-hub"])
    else:
        has_cuda = (os.name == "nt" or platform.system() == "Linux") and _has_nvidia_gpu()
        torch_spec = _probe_torch_spec(py_bin)
        if has_cuda:
            if "+cu" not in torch_spec.get("torch", ""):
                cuda_tag = _detect_nvidia_cuda_tag(venv_py_minor)
                print(f"检测到 NVIDIA 显卡，正在安装 CUDA ({cuda_tag}) 版 PyTorch…", flush=True)
                pip_install(["torch", "torchaudio"], extra_args=["--index-url", _build_url("https", "download.pytorch.org", f"/whl/{cuda_tag}")])
                torch_spec = _probe_torch_spec(py_bin)
        else:
            if not torch_spec.get("torch"):
                print("未检测到 NVIDIA CUDA 显卡，正在安装 CPU 版 PyTorch…", flush=True)
                pip_install(["torch", "torchaudio"])
                torch_spec = _probe_torch_spec(py_bin)
        extra_pkgs = ["numpy", "huggingface-hub", "faster-qwen3-tts"]
        extra_args = []
        if has_cuda and "+cu" in torch_spec.get("torch", ""):
            detected_tag = torch_spec["torch"].split("+")[-1]
            extra_pkgs.append(f"torch=={torch_spec['torch']}")
            if torch_spec.get("torchaudio"):
                extra_pkgs.append(f"torchaudio=={torch_spec['torchaudio']}")
            extra_args.extend(["--extra-index-url", _build_url("https", "download.pytorch.org", f"/whl/{detected_tag}")])
            if uv:
                extra_args.extend(["--index-strategy", "unsafe-best-match"])
        pip_install(extra_pkgs, extra_args=extra_args)

    print("[3/4] 正在下载 Qwen3-TTS-12Hz-0.6B-Base 权重（约 1.2 GB，支持断点续传）…", flush=True)
    hf_endpoint = _select_hf_endpoint()
    dl_env = env.copy()
    dl_env["HF_ENDPOINT"] = hf_endpoint
    dl_env["HF_HUB_DISABLE_TELEMETRY"] = "1"

    if variant == "gguf":
        gguf_dir = install_dir / "gguf"
        gguf_dir.mkdir(parents=True, exist_ok=True)
        for expected_sha, filename, repo_id, revision in QWEN_GGUF_FILES:
            dest = gguf_dir / filename
            if _sha256_matches(dest, expected_sha):
                print(f"已校验本地模型 {filename}，跳过下载。", flush=True)
                continue
            dl_code = (
                "from huggingface_hub import hf_hub_download; "
                f"hf_hub_download(repo_id={repo_id!r}, filename={filename!r}, "
                f"revision={revision!r}, local_dir={str(gguf_dir)!r})"
            )
            _run([str(py_bin), "-c", dl_code], env=dl_env)
            if not _sha256_matches(dest, expected_sha):
                raise RuntimeError(f"模型 {filename} 校验失败或下载不完整，请重新点击「一键下载安装」继续。")
    else:
        model_dir = install_dir / "Qwen3-TTS-12Hz-0.6B-Base"
        model_dir.mkdir(parents=True, exist_ok=True)
        dl_code = (
            "from huggingface_hub import snapshot_download; "
            f"snapshot_download(repo_id={QWEN_HF_REPO!r}, local_dir={str(model_dir)!r})"
        )
        _run([str(py_bin), "-c", dl_code], env=dl_env)

    if not _weights_present(install_dir, variant):
        raise RuntimeError("Qwen3-TTS 模型权重下载不完整，请重新点击「一键下载安装」继续断点续传。")

    print("[4/4] 正在写入 AuraPet Qwen3-TTS 安装清单…", flush=True)
    meta = {
        "installed": True,
        "variant": variant,
        "root": str(install_dir),
        "python": str(py_bin),
        "cuda": has_cuda,
    }
    (install_dir / "installed.json").write_text(json.dumps(meta, ensure_ascii=False, indent=2), encoding="utf-8")
    print("Qwen3-TTS 0.6B 安装完成！现在可以直接点击「启动本地服务」。", flush=True)


def _serve_process_with_cleanup(cmd, cwd, env):
    """Run server.py without leaving orphan child trees or broken stdout pipes."""
    cmd_str = [str(a) for a in cmd]
    if os.name != "nt":
        os.chdir(str(cwd))
        os.execvpe(cmd_str[0], cmd_str, env)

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
    py_bin = _resolve_existing_venv_python(install_dir)
    server_script = install_dir / "server.py"
    if not server_script.is_file():
        _ensure_server_scripts(install_dir)
    if not server_script.is_file() or not py_bin.is_file():
        raise RuntimeError("尚未完成 Qwen3-TTS 安装，请先点击「一键下载安装」。")

    variant = _resolve_variant(args.variant)
    meta_path = install_dir / "installed.json"
    if args.variant == "auto" and meta_path.is_file():
        try:
            variant = _resolve_variant(json.loads(meta_path.read_text(encoding="utf-8")).get("variant", "auto"))
        except Exception:
            pass

    backend = "metal" if variant == "gguf" else "torch"
    env = os.environ.copy()
    env.setdefault("PYTHONUNBUFFERED", "1")

    cmd = [
        str(py_bin), "-u", str(server_script),
        "--backend", backend,
        "--port", str(args.port),
        "--voices", str(install_dir / "voices.json"),
    ]
    if args.role_database:
        cmd.extend(["--role-database", str(args.role_database)])
    if variant == "gguf":
        cmd.extend([
            "--talker", str(install_dir / "gguf" / "qwen-talker-0.6b-base-Q8_0.gguf"),
            "--codec", str(install_dir / "gguf" / "qwen-tokenizer-12hz-Q8_0.gguf"),
        ])
    else:
        cmd.extend(["--model", str(install_dir / "Qwen3-TTS-12Hz-0.6B-Base")])

    print(f"正在启动 Qwen3-TTS 本地语音服务（http://127.0.0.1:{args.port}，backend={backend}）…", flush=True)
    _serve_process_with_cleanup(cmd, cwd=install_dir, env=env)


def main():
    parser = argparse.ArgumentParser(description="AuraPet Qwen3-TTS 0.6B 一键安装与本地服务管理")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_status = sub.add_parser("status")
    p_status.add_argument("--install-dir", type=Path, required=True)

    p_install = sub.add_parser("install")
    p_install.add_argument("--install-dir", type=Path, required=True)
    p_install.add_argument("--variant", choices=("auto", "gguf", "safetensors"), default="auto")

    p_serve = sub.add_parser("serve")
    p_serve.add_argument("--install-dir", type=Path, required=True)
    p_serve.add_argument("--port", type=int, default=17860)
    p_serve.add_argument("--variant", choices=("auto", "gguf", "safetensors"), default="auto")
    p_serve.add_argument("--role-database", type=Path, default=None)

    args = parser.parse_args()
    if args.cmd == "status":
        cmd_status(args)
    elif args.cmd == "install":
        cmd_install(args)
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
        print(f"Qwen3-TTS 管理任务未完成：{exc}", file=sys.stderr, flush=True)
        sys.exit(1)
