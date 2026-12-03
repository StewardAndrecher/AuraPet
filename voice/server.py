#!/usr/bin/env python3
"""Optional local Qwen PCM streaming service for AuraPet."""

import argparse
from collections import OrderedDict, deque
from contextlib import closing
import gc
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import sqlite3
import sys
from tempfile import TemporaryDirectory
from threading import Condition, Lock, Thread
import time
import uuid


ROOT = Path(__file__).resolve().parent
MODEL_ID = "Qwen/Qwen3-TTS-12Hz-0.6B-Base"
SAMPLE_RATE = 24000
ROLE_CACHE_LIMIT = 24
BURST_WORKER_IDLE_SEC = 180.0
MAX_WORKER_CAP = 3
ROLE_VOICE = re.compile(r"gifpet-role-([a-z0-9-]{1,40})-(zh|ja|en)")
LANGUAGES = {"zh": "Chinese", "ja": "Japanese", "en": "English"}
PROBE_TEXT = {"Chinese": "你好，我准备好了。", "Japanese": "こんにちは。準備できました。", "English": "Hello, I am ready."}


def load_voices(path):
    if not path.exists():
        return {}
    raw = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(raw, dict):
        raise ValueError("voices.json 必须是音色配置对象。")
    voices = {}
    for name, entry in raw.items():
        if not isinstance(entry, dict):
            raise ValueError(f"音色 {name} 需要配置 ref_audio、ref_text、language。")
        audio = (path.parent / entry["ref_audio"]).resolve()
        transcript = entry["ref_text"].strip()
        if not audio.is_file() or not transcript:
            raise ValueError(f"音色 {name} 需要可读的参考录音及准确台词。")
        voices[name] = {
            "ref_audio": str(audio),
            "ref_text": transcript,
            "language": entry.get("language", "Chinese"),
        }
    return voices


def role_reference(database, name):
    match = ROLE_VOICE.fullmatch(name)
    if match is None or not database.is_file():
        return None
    role_id, language = match.groups()
    path = f"voice/ref-{language}.wav"
    try:
        with closing(sqlite3.connect(database.resolve().as_uri() + "?mode=ro", uri=True, timeout=1)) as connection:
            row = connection.execute(
                "SELECT s.voices, f.bytes FROM role_share s "
                "JOIN role_share_files f ON f.role_id=s.role_id "
                "WHERE s.role_id=? AND f.path=? AND length(f.bytes) BETWEEN 45 AND 16777216",
                (role_id, path),
            ).fetchone()
            if row is not None:
                profile = json.loads(row[0]).get(language, {})
                transcript = profile.get("ref_text")
                if profile.get("ref_audio") == path and isinstance(transcript, str) and 0 < len(transcript.strip()) <= 800:
                    return row[1], transcript.strip(), LANGUAGES[language]
            # Fallback: pick the best transcribed corpus clip directly if ref-<lang>.wav has not been materialized yet.
            share_row = connection.execute(
                "SELECT transcripts FROM role_share WHERE role_id=?",
                (role_id,),
            ).fetchone()
            if share_row is None:
                return None
            transcripts = json.loads(share_row[0] or "{}")
            prefix = f"voice/corpus/{language}/"
            best = None
            for clip_path, clip_bytes in connection.execute(
                "SELECT path, bytes FROM role_share_files "
                "WHERE role_id=? AND path LIKE ? AND length(bytes) BETWEEN 45 AND 16777216 ORDER BY path",
                (role_id, prefix + "%"),
            ):
                text = transcripts.get(clip_path, "")
                if not isinstance(text, str) or not 0 < len(text.strip()) <= 800:
                    continue
                approx_sec = max(0.0, (len(clip_bytes) - 44) / 88200.0)
                score = abs(approx_sec - 5.0) + (20.0 if approx_sec < 1.5 or approx_sec > 15.0 else 0.0)
                if best is None or score < best[0]:
                    best = (score, clip_bytes, text.strip())
            if best is not None:
                return best[1], best[2], LANGUAGES[language]
    except (sqlite3.Error, ValueError, KeyError, TypeError):
        return None
    return None


class ModelSlot:
    def __init__(self, slot_id, model, prompts):
        self.slot_id = slot_id
        self.model = model
        self.prompts = prompts
        self.busy = False
        self.last_used = time.monotonic()

    def close(self):
        self.model = None
        self.prompts.clear()


class QwenSpeech:
    def __init__(self, args, voices):
        import numpy as np
        self.np = np
        self.args = args
        self.voices = voices
        self.backend = args.backend
        self.role_database = args.role_database
        self.role_samples = TemporaryDirectory(prefix="gif-pet-audio-")
        self.role_cache = OrderedDict()
        self._cache_lock = Lock()
        self._pool_lock = Lock()
        self._pool_cond = Condition(self._pool_lock)
        self.max_workers = max(1, min(MAX_WORKER_CAP, int(getattr(args, "max_workers", 1))))
        self.idle_unload_sec = max(0.0, float(getattr(args, "idle_unload_sec", 0.0)))
        self.slots = []
        self._creating = 0
        self._next_slot_id = 1
        self._stop_reaper = False

        if self.backend in {"ggml", "metal"} and (not args.talker.is_file() or not args.codec.is_file()):
            raise ValueError("请解压 Apple Silicon 模型包，或通过 --talker 和 --codec 指定 GGUF。")
        if self.backend == "torch":
            import torch
            if not (args.model / "model.safetensors").is_file():
                raise ValueError("请解压官方 Qwen 模型包，或用 --model 指定模型目录。")
            self._torch_device = "cuda:0" if torch.cuda.is_available() else "cpu"
            if self._torch_device.startswith("cuda"):
                if hasattr(torch.cuda, "is_bf16_supported") and torch.cuda.is_bf16_supported():
                    self._torch_dtype = torch.bfloat16
                else:
                    major, _ = torch.cuda.get_device_capability(0)
                    self._torch_dtype = torch.float16 if major >= 7 else torch.float32
            else:
                self._torch_dtype = torch.float32
            if self._torch_device == "cpu":
                print("提示：未检测到可用 CUDA GPU，Qwen3-TTS 将以 CPU 模式运行（首次合成较慢）。", flush=True)

        self.slots.append(self._build_slot())
        self._reaper = Thread(target=self._reaper_loop, name="qwen-pool-reaper", daemon=True)
        self._reaper.start()

    def _build_slot(self):
        slot_id = self._next_slot_id
        self._next_slot_id += 1
        prompts = {}
        if self.backend == "metal":
            from metal_backend import MetalQwen
            model = MetalQwen(self.args.talker, self.args.codec)
        elif self.backend == "ggml":
            from faster_qwen3_tts import FasterQwen3TTS
            model = FasterQwen3TTS.from_pretrained(
                MODEL_ID, backend="ggml", gguf_talker_path=str(self.args.talker.resolve()),
                gguf_codec_path=str(self.args.codec.resolve()),
            )
        else:
            from faster_qwen3_tts import FasterQwen3TTS
            model = FasterQwen3TTS.from_pretrained(
                str(self.args.model.resolve()), backend="torch", dtype=self._torch_dtype, device=self._torch_device,
            )
            for name, voice in self.voices.items():
                prompts[name] = model.model.create_voice_clone_prompt(
                    ref_audio=voice["ref_audio"], ref_text=voice["ref_text"],
                )
        return ModelSlot(slot_id, model, prompts)

    def _dispose_slots(self, victims):
        if not victims:
            return
        for slot in victims:
            slot.close()
        gc.collect()
        if self.backend == "torch":
            try:
                import torch
                if torch.cuda.is_available():
                    torch.cuda.empty_cache()
            except Exception:
                pass

    def _reaper_loop(self):
        while not self._stop_reaper:
            time.sleep(15.0)
            now = time.monotonic()
            victims = []
            with self._pool_cond:
                while len(self.slots) > 1:
                    candidates = [s for s in self.slots if not s.busy and (now - s.last_used) >= BURST_WORKER_IDLE_SEC]
                    if not candidates:
                        break
                    oldest = min(candidates, key=lambda s: s.last_used)
                    self.slots.remove(oldest)
                    victims.append(oldest)
                while len(self.slots) > self.max_workers:
                    idle_now = [s for s in self.slots if not s.busy]
                    if not idle_now:
                        break
                    oldest = min(idle_now, key=lambda s: s.last_used)
                    self.slots.remove(oldest)
                    victims.append(oldest)
                if (self.idle_unload_sec > 0.0 and len(self.slots) == 1 and self._creating == 0
                        and not self.slots[0].busy and (now - self.slots[0].last_used) >= self.idle_unload_sec):
                    victims.append(self.slots.pop())
                if victims:
                    self._pool_cond.notify_all()
            self._dispose_slots(victims)

    def _acquire_slot(self):
        while True:
            should_create = False
            with self._pool_cond:
                idle = [s for s in self.slots if not s.busy]
                if idle:
                    slot = max(idle, key=lambda s: s.last_used)
                    slot.busy = True
                    slot.last_used = time.monotonic()
                    return slot
                if len(self.slots) + self._creating < self.max_workers:
                    self._creating += 1
                    should_create = True
                else:
                    self._pool_cond.wait(timeout=1.0)
            if should_create:
                try:
                    slot = self._build_slot()
                    slot.busy = True
                    slot.last_used = time.monotonic()
                except Exception:
                    with self._pool_cond:
                        self._creating -= 1
                        self._pool_cond.notify_all()
                    raise
                with self._pool_cond:
                    self._creating -= 1
                    self.slots.append(slot)
                    self._pool_cond.notify_all()
                return slot

    def _release_slot(self, slot):
        victims = []
        with self._pool_cond:
            slot.busy = False
            slot.last_used = time.monotonic()
            if len(self.slots) > self.max_workers and slot in self.slots:
                self.slots.remove(slot)
                victims.append(slot)
            self._pool_cond.notify_all()
        self._dispose_slots(victims)

    def update_config(self, max_workers=None, idle_unload_sec=None):
        victims = []
        with self._pool_cond:
            if max_workers is not None:
                self.max_workers = max(1, min(MAX_WORKER_CAP, int(max_workers)))
            if idle_unload_sec is not None:
                self.idle_unload_sec = max(0.0, float(idle_unload_sec))
            while len(self.slots) > self.max_workers:
                idle_now = [s for s in self.slots if not s.busy]
                if not idle_now:
                    break
                oldest = min(idle_now, key=lambda s: s.last_used)
                self.slots.remove(oldest)
                victims.append(oldest)
            self._pool_cond.notify_all()
            status = self._pool_status_unlocked()
        self._dispose_slots(victims)
        return status

    def _pool_status_unlocked(self):
        return {
            "loaded_workers": len(self.slots),
            "busy_workers": sum(1 for s in self.slots if s.busy),
            "max_workers": self.max_workers,
            "idle_unload_sec": self.idle_unload_sec,
            "role_cache_limit": ROLE_CACHE_LIMIT,
        }

    def pool_status(self):
        with self._pool_cond:
            return self._pool_status_unlocked()

    def packaged_voice(self, reference, slot):
        audio, transcript, language = reference
        digest = sha256(audio)
        digest.update(transcript.encode("utf-8"))
        digest.update(language.encode("ascii"))
        key = digest.hexdigest()
        with self._cache_lock:
            if key in self.role_cache:
                self.role_cache.move_to_end(key)
                _, voice = self.role_cache[key]
            else:
                path = Path(self.role_samples.name) / (key + ".wav")
                path.write_bytes(audio)
                voice = {"ref_audio": str(path), "ref_text": transcript, "language": language}
                self.role_cache[key] = (path, voice)
                while len(self.role_cache) > ROLE_CACHE_LIMIT:
                    _, (old_path, _) = self.role_cache.popitem(last=False)
                    old_path.unlink(missing_ok=True)
        options = {}
        if self.backend == "torch":
            prompt_key = f"__role__:{key}"
            if prompt_key not in slot.prompts:
                slot.prompts[prompt_key] = slot.model.model.create_voice_clone_prompt(
                    ref_audio=voice["ref_audio"], ref_text=transcript,
                )
            options = {
                "non_streaming_mode": False,
                "voice_clone_prompt": slot.prompts[prompt_key],
            }
        return voice, options

    def stream(self, name, text, reference=None):
        slot = self._acquire_slot()
        try:
            if reference is None:
                voice = self.voices[name]
                options = {"non_streaming_mode": False, "voice_clone_prompt": slot.prompts[name]} if name in slot.prompts else {}
            else:
                voice, options = self.packaged_voice(reference, slot)
            with closing(slot.model.generate_voice_clone_streaming(
                text=text, chunk_size=8, **voice, **options,
            )) as generated:
                for audio, rate, _ in generated:
                    if rate != SAMPLE_RATE:
                        raise ValueError(f"期望 24000Hz PCM，服务获得了 {rate}Hz。")
                    pcm = self.np.clip(audio * 32768, -32768, 32767).astype("<i2").tobytes()
                    if pcm:
                        yield pcm
        finally:
            self._release_slot(slot)

    def warm_up(self):
        if self.backend == "metal" and not self.voices and self.slots:
            self.slots[0].model.warm_up()
        for name, voice in self.voices.items():
            chunks = self.stream(name, PROBE_TEXT.get(voice["language"], "Hello. I am ready."))
            with closing(chunks):
                for _ in chunks:
                    pass


class VoiceMetrics:
    def __init__(self, window=256):
        self._lock = Lock()
        self._total = 0
        self._errors = 0
        self._latencies = deque(maxlen=window)

    def record(self, latency_ms, ok):
        with self._lock:
            self._total += 1
            if not ok:
                self._errors += 1
            self._latencies.append(float(latency_ms))

    def snapshot(self):
        with self._lock:
            samples = sorted(self._latencies)
            def pct(p):
                if not samples:
                    return 0.0
                idx = max(0, min(len(samples) - 1, int(round(p * (len(samples) - 1)))))
                return round(samples[idx], 1)
            return {
                "requests_total": self._total,
                "errors_total": self._errors,
                "error_rate": round(self._errors / self._total, 4) if self._total else 0.0,
                "p50_ms": pct(0.50),
                "p95_ms": pct(0.95),
            }


def make_handler(engine):
    metrics = VoiceMetrics()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def _trace_id(self):
            incoming = (self.headers.get("X-Request-Id") or "").strip()
            return incoming[:32] if incoming else uuid.uuid4().hex[:12]

        def _emit_log(self, level, trace_id, endpoint, status, latency_ms, detail=""):
            record = {
                "ts": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                "level": level,
                "component": "voice_server",
                "trace_id": trace_id,
                "endpoint": endpoint,
                "status": status,
                "latency_ms": round(latency_ms, 1),
            }
            if detail:
                record["detail"] = str(detail)[:240]
            print(json.dumps(record, ensure_ascii=False), flush=True)

        def do_GET(self):
            if self.path != "/health":
                self.send_error(404)
                return
            payload = {"ready": True, "sample_rate": SAMPLE_RATE, "voices": list(engine.voices)}
            payload.update(engine.pool_status())
            payload["metrics"] = metrics.snapshot()
            self.reply(payload)

        def reply(self, value, trace_id=None):
            body = json.dumps(value).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            if trace_id:
                self.send_header("X-Request-Id", trace_id)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            started = time.monotonic()
            trace_id = self._trace_id()
            if self.path == "/v1/config":
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                    if not 0 < length <= 4_096:
                        raise ValueError
                    data = json.loads(self.rfile.read(length))
                    if not isinstance(data, dict):
                        raise ValueError
                    max_workers = data.get("max_workers")
                    idle_unload_sec = data.get("idle_unload_sec")
                    if max_workers is not None and not isinstance(max_workers, int):
                        raise ValueError
                    if idle_unload_sec is not None and not isinstance(idle_unload_sec, (int, float)):
                        raise ValueError
                    status = engine.update_config(
                        max_workers=max_workers,
                        idle_unload_sec=idle_unload_sec,
                    )
                except (ValueError, KeyError, TypeError):
                    self.send_error(400, "Invalid config payload")
                    self.close_connection = True
                    self._emit_log("WARN", trace_id, self.path, 400, (time.monotonic() - started) * 1000.0, "invalid_config")
                    return
                self.reply({"ok": True, **status}, trace_id=trace_id)
                self._emit_log("INFO", trace_id, self.path, 200, (time.monotonic() - started) * 1000.0)
                return
            if self.path != "/v1/audio/speech":
                self.send_error(404)
                return
            try:
                length = int(self.headers.get("Content-Length", "0"))
                if not 0 < length <= 16_384:
                    raise ValueError
                data = json.loads(self.rfile.read(length))
                text, voice = data["input"], data["voice"]
                if (not isinstance(text, str) or not 0 < len(text.strip()) <= 350
                    or not isinstance(voice, str) or not 0 < len(voice) <= 80
                    or data.get("response_format", "pcm") != "pcm"):
                    raise ValueError
            except (ValueError, KeyError, TypeError):
                metrics.record((time.monotonic() - started) * 1000.0, False)
                self._emit_log("WARN", trace_id, self.path, 400, (time.monotonic() - started) * 1000.0, "invalid_payload")
                self.send_error(400, "Invalid text, voice or audio format")
                self.close_connection = True
                return
            reference = None
            if voice not in engine.voices:
                reference = role_reference(engine.role_database, voice)
                if reference is None:
                    metrics.record((time.monotonic() - started) * 1000.0, False)
                    self._emit_log("WARN", trace_id, self.path, 400, (time.monotonic() - started) * 1000.0, "voice_not_found")
                    self.send_error(400, "Voice not found")
                    return
            chunks = engine.stream(voice, text, reference)
            with closing(chunks):
                try:
                    first = next(chunks)
                except Exception as error:
                    elapsed_ms = (time.monotonic() - started) * 1000.0
                    metrics.record(elapsed_ms, False)
                    self._emit_log("ERROR", trace_id, self.path, 503, elapsed_ms, f"synthesis_failed: {error}")
                    self.send_error(503, "Audio unavailable")
                    return
                try:
                    self.send_response(200)
                    self.send_header("Content-Type", "audio/pcm")
                    self.send_header("X-Request-Id", trace_id)
                    self.send_header("Transfer-Encoding", "chunked")
                    self.end_headers()
                    self.write_chunk(first)
                    for data in chunks:
                        self.write_chunk(data)
                    self.wfile.write(b"0\r\n\r\n")
                    self.wfile.flush()
                    elapsed_ms = (time.monotonic() - started) * 1000.0
                    metrics.record(elapsed_ms, True)
                    self._emit_log("INFO", trace_id, self.path, 200, elapsed_ms)
                except (BrokenPipeError, ConnectionResetError, TimeoutError):
                    self.close_connection = True
                    self._emit_log("WARN", trace_id, self.path, 499, (time.monotonic() - started) * 1000.0, "client_disconnected")
                except Exception as error:
                    elapsed_ms = (time.monotonic() - started) * 1000.0
                    metrics.record(elapsed_ms, False)
                    self._emit_log("ERROR", trace_id, self.path, 500, elapsed_ms, f"stream_stopped: {error}")
                    self.close_connection = True

        def write_chunk(self, data):
            self.wfile.write(f"{len(data):x}\r\n".encode("ascii"))
            self.wfile.write(data)
            self.wfile.write(b"\r\n")
            self.wfile.flush()

    return Handler


def default_role_database():
    database = ROOT.parent / "roles.sqlite3"
    if database.exists():
        return database
    if sys.platform == "darwin":
        return Path.home() / "Library" / "Application Support" / "Gif-Pet" / "Gif-Pet" / "roles.sqlite3"
    if sys.platform == "win32":
        local_app_data = os.environ.get("LOCALAPPDATA")
        if local_app_data:
            return Path(local_app_data) / "Gif-Pet" / "Gif-Pet" / "roles.sqlite3"
    return database


def arguments():
    parser = argparse.ArgumentParser(description="AuraPet Qwen3-TTS 0.6B 本机流式语音服务")
    default_backend = "metal" if sys.platform == "darwin" else "torch"
    parser.add_argument("--backend", choices=("torch", "ggml", "metal"), default=default_backend)
    parser.add_argument("--port", type=int, default=int(os.environ.get("AURAPET_VOICE_PORT", "17860")))
    parser.add_argument("--max-workers", type=int, default=int(os.environ.get("AURAPET_VOICE_MAX_WORKERS", "1")))
    parser.add_argument("--idle-unload-sec", type=float, default=float(os.environ.get("AURAPET_VOICE_IDLE_UNLOAD_SEC", "0")))
    parser.add_argument("--role-database", type=Path, default=default_role_database())
    parser.add_argument("--voices", type=Path, default=ROOT / "voices.json")
    parser.add_argument("--model", type=Path, default=ROOT / "Qwen3-TTS-12Hz-0.6B-Base")
    parser.add_argument("--talker", type=Path, default=ROOT / "gguf" / "qwen-talker-0.6b-base-Q8_0.gguf")
    parser.add_argument("--codec", type=Path, default=ROOT / "gguf" / "qwen-tokenizer-12hz-Q8_0.gguf")
    return parser.parse_args()


def main():
    args = arguments()
    if args.backend in {"ggml", "metal"} and sys.platform == "darwin":
        os.environ.setdefault("GGML_BACKEND", "MTL0")
    try:
        voices = load_voices(args.voices)
        engine = QwenSpeech(args, voices)
        print("正在预热音色…", flush=True)
        engine.warm_up()
    except Exception as error:
        raise SystemExit(f"语音服务无法启动 · {error}") from error
    try:
        server = ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(engine))
    except OSError as error:
        raise SystemExit(f"语音服务端口 127.0.0.1:{args.port} 已被占用或不可用 · {error}") from error
    with server:
        print(f"语音服务就绪 http://127.0.0.1:{args.port}/v1/audio/speech", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
