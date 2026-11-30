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
import wave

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


def _probe_cuda(python_bin):
    try:
        out = subprocess.check_output(
            [str(python_bin), "-c", "import torch; print('1' if torch.cuda.is_available() else '0')"],
            stderr=subprocess.DEVNULL, text=True, timeout=15,
        ).strip()
        return out == "1"
    except Exception:
        return False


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

    has_cuda = _probe_cuda(python_bin)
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
            "未检测到可用 NVIDIA CUDA 显卡，已保留标准语料导出包（如需强行在 CPU 上训练，可在引擎设置中切换为「强制 CPU」）。",
            flush=True,
        )
        return weights

    print(
        f"检测到本机 GPT-SoVITS 目录 {root}（版本：{variant}，CUDA：{'可用' if has_cuda else 'CPU 模式'}），"
        "正在执行一键预处理…",
        flush=True,
    )
    version_tag = "v2ProPlus" if variant == "v2ProPlus" else "v2Pro"
    prep_dir = root / "GPT_SoVITS" / "prepare_datasets"
    if not (prep_dir / "1-get-text.py").is_file():
        print("提示：当前 GPT-SoVITS 目录缺少标准预处理脚本，请通过其 WebUI 导入已导出的 .list 文件。", flush=True)
        return weights

    for lang, list_path in lists.items():
        lang_exp = f"{exp_name}_{lang}"
        opt_dir = root / "logs" / lang_exp
        opt_dir.mkdir(parents=True, exist_ok=True)
        env = os.environ.copy()
        env.update({
            "inp_text": list_path,
            "inp_wav_dir": str(Path(list_path).parent / "wav"),
            "exp_name": lang_exp,
            "opt_dir": str(opt_dir),
            "i_part": "0",
            "all_parts": "1",
            "_CUDA_VISIBLE_DEVICES": "0" if has_cuda else "",
            "is_half": "True" if has_cuda else "False",
            "version": version_tag,
            "PYTHONPATH": str(root) + os.pathsep + str(root / "GPT_SoVITS"),
        })
        start_ts = time.time()
        print(f"[{lang}] 正在提取文本音素、HuBERT 与语义特征…", flush=True)
        for script_name in ("1-get-text.py", "2-get-hubert-wav32k.py", "3-get-semantic.py"):
            script = prep_dir / script_name
            if script.is_file():
                _run([python_bin, str(script)], cwd=root, env=env)
        print(
            f"[{lang}] 预处理已完成（logs/{lang_exp}）。"
            f"请根据 GPT-SoVITS 目录内的 pretrained_models 在 WebUI 点击开始训练（推荐 GPT {gpt_epochs} 轮 / SoVITS {sovits_epochs} 轮）。",
            flush=True,
        )
        gpt_ckpt = _latest_matching(root / f"GPT_weights_{version_tag}", f"{lang_exp}*.ckpt", start_ts)
        sovits_pth = _latest_matching(root / f"SoVITS_weights_{version_tag}", f"{lang_exp}*.pth", start_ts)
        if gpt_ckpt or sovits_pth:
            weights[lang] = {"gpt": gpt_ckpt, "sovits": sovits_pth}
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
