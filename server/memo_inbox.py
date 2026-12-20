#!/usr/bin/env python3
"""Memo inbox: receives everyday-stick voice memos, transcribes them locally with whisper.cpp,
and writes one Markdown note per memo (audio embedded) into a folder, e.g. an Obsidian vault.

Standard library only. Upload contract: docs/MEMO_UPLOAD.md. Configuration by environment:

  MEMO_TOKEN_FILE   file holding the bearer token (required)
  MEMO_NOTES_DIR    folder for notes, e.g. ~/obsidian-vault/INBOX/Memos (required)
  MEMO_STORE_DIR    raw uploads and state (default ~/memo-inbox/store)
  MEMO_BIND         address:port to listen on (default 0.0.0.0:8770)
  WHISPER_BIN       whisper.cpp CLI (default ~/memo-inbox/whisper.cpp/build/bin/whisper-cli)
  WHISPER_MODEL     ggml model (default ~/memo-inbox/whisper.cpp/models/ggml-large-v3-turbo-q5_0.bin)
  WHISPER_LANG      language code or "auto" (default auto)
  WHISPER_THREADS   threads (default 8)
  WHISPER_VAD       Silero VAD model; skips silence, which Whisper otherwise fills with phrases
                    like "Thank you." (default ~/memo-inbox/whisper.cpp/models/ggml-silero-v5.1.2.bin)
"""
import hmac
import json
import os
import queue
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

HOME = Path.home()
TOKEN = Path(os.environ["MEMO_TOKEN_FILE"]).expanduser().read_text().strip()
NOTES = Path(os.environ["MEMO_NOTES_DIR"]).expanduser()
STORE = Path(os.environ.get("MEMO_STORE_DIR", HOME / "memo-inbox/store")).expanduser()
HOST, PORT = os.environ.get("MEMO_BIND", "0.0.0.0:8770").rsplit(":", 1)
WHISPER = Path(os.environ.get("WHISPER_BIN", HOME / "memo-inbox/whisper.cpp/build/bin/whisper-cli")).expanduser()
MODEL = Path(os.environ.get("WHISPER_MODEL", HOME / "memo-inbox/whisper.cpp/models/ggml-large-v3-turbo-q5_0.bin")).expanduser()
LANG = os.environ.get("WHISPER_LANG", "auto")
THREADS = os.environ.get("WHISPER_THREADS", "8")
VAD = Path(os.environ.get("WHISPER_VAD", HOME / "memo-inbox/whisper.cpp/models/ggml-silero-v5.1.2.bin")).expanduser()
MAX_BODY = 4 * 1024 * 1024          # a 120 s take is about 250 KB
TAKE_RE = re.compile(r"^\d{1,3}$")
DEVICE_RE = re.compile(r"^[A-Za-z0-9_-]{1,32}$")

jobs: "queue.Queue[Path]" = queue.Queue()


def log(msg: str) -> None:
    print(f"{datetime.now().isoformat(timespec='seconds')} {msg}", flush=True)


def parse_created(value: str | None) -> datetime:
    if value:
        try:
            return datetime.strptime(value, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)
        except ValueError:
            pass
    return datetime.now(timezone.utc)


class Handler(BaseHTTPRequestHandler):
    server_version = "memo-inbox/1"

    def log_message(self, fmt, *args):  # quiet default access log
        pass

    def reply(self, code: int, body: dict) -> None:
        data = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path == "/healthz":
            self.reply(200, {"ok": True, "queued": jobs.qsize()})
        else:
            self.reply(404, {"error": "not found"})

    def do_POST(self):
        if self.path not in ("/", "/ingest"):
            return self.reply(404, {"error": "not found"})
        auth = self.headers.get("Authorization", "")
        if not hmac.compare_digest(auth.encode(), f"Bearer {TOKEN}".encode()):
            return self.reply(401, {"error": "unauthorized"})
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            length = 0
        if length <= 0 or length > MAX_BODY:
            return self.reply(413, {"error": "bad length"})
        take = self.headers.get("X-Take-Name", "")
        device = self.headers.get("X-Device", "stick")
        if not TAKE_RE.match(take) or not DEVICE_RE.match(device):
            return self.reply(400, {"error": "bad take or device"})
        if self.headers.get("X-Take-Format", "opus") != "opus":
            return self.reply(415, {"error": "opus only"})
        body = self.rfile.read(length)
        if len(body) != length or not body.startswith(b"OggS"):
            return self.reply(400, {"error": "not an Ogg file"})

        created = parse_created(self.headers.get("X-Take-Created"))
        key = f"{device}-{created.strftime('%Y%m%dT%H%M%SZ')}-{int(take):03d}"
        audio = STORE / "audio" / f"{key}.opus"
        meta = STORE / "audio" / f"{key}.json"
        if audio.exists():  # retry after a lost response: same take, already queued or done
            return self.reply(200, {"ok": True, "duplicate": True})
        audio.parent.mkdir(parents=True, exist_ok=True)
        tmp = audio.with_suffix(".part")
        tmp.write_bytes(body)
        meta.write_text(json.dumps({
            "device": device,
            "take": int(take),
            "created": created.isoformat(),
            "duration_ms": int(self.headers.get("X-Take-Duration-Ms", "0") or 0),
        }))
        tmp.rename(audio)
        jobs.put(audio)
        log(f"received {key} ({length} bytes)")
        self.reply(202, {"ok": True})


def transcribe(audio: Path) -> tuple[str, str]:
    with tempfile.TemporaryDirectory() as td:
        wav = Path(td) / "in.wav"
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", str(audio), "-ar", "16000", "-ac", "1", str(wav)],
                       check=True, timeout=120)
        out = Path(td) / "out"
        cmd = [str(WHISPER), "-m", str(MODEL), "-f", str(wav), "-l", LANG, "-t", THREADS, "-nt", "-otxt", "-of", str(out)]
        if VAD.exists():
            cmd += ["--vad", "-vm", str(VAD)]
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=900)
        if p.returncode != 0:
            raise RuntimeError(p.stderr.strip().splitlines()[-1] if p.stderr.strip() else "whisper failed")
        m = re.search(r"auto-detected language: (\w+)", p.stderr)
        lang = m.group(1) if m else LANG
        txt = Path(f"{out}.txt")
        text = txt.read_text().strip() if txt.exists() else ""
        return " ".join(line.strip() for line in text.splitlines() if line.strip()), lang


def write_note(audio: Path) -> None:
    info = json.loads(audio.with_suffix(".json").read_text())
    created = datetime.fromisoformat(info["created"]).astimezone()  # server's local time for names
    base = f"{created.strftime('%Y-%m-%d %H%M')} memo {info['take']:03d}"
    try:
        text, lang = transcribe(audio)
        if not text:
            text = "(no speech detected)"
    except Exception as e:  # keep the memo even when transcription fails
        text, lang = f"(transcription failed: {e})", "unknown"
    att_dir = NOTES / "audio"
    att_dir.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(audio, att_dir / f"{base}.ogg")   # Obsidian plays Ogg Opus as .ogg
    secs = info["duration_ms"] / 1000
    note = (
        "---\n"
        f"created: {created.isoformat(timespec='seconds')}\n"
        f"duration: {secs:.0f} s\n"
        f"language: {lang}\n"
        f"source: {info['device']} take {info['take']:03d}\n"
        "tags: [memo]\n"
        "---\n\n"
        f"{text}\n\n"
        f"![[{base}.ogg]]\n"
    )
    tmp = NOTES / f".{base}.md.tmp"
    tmp.write_text(note)
    tmp.rename(NOTES / f"{base}.md")
    audio.with_suffix(".done").touch()
    log(f"note {base}.md ({lang}, {len(text)} chars)")


def worker() -> None:
    while True:
        audio = jobs.get()
        t0 = time.time()
        try:
            write_note(audio)
        except Exception as e:
            log(f"error {audio.name}: {e}")
        log(f"took {time.time() - t0:.1f} s")


def main() -> None:
    NOTES.mkdir(parents=True, exist_ok=True)
    (STORE / "audio").mkdir(parents=True, exist_ok=True)
    for audio in sorted((STORE / "audio").glob("*.opus")):  # finish anything left from a restart
        if not audio.with_suffix(".done").exists():
            jobs.put(audio)
    threading.Thread(target=worker, daemon=True).start()
    log(f"listening on {HOST}:{PORT}, notes in {NOTES}")
    ThreadingHTTPServer((HOST, int(PORT)), Handler).serve_forever()


if __name__ == "__main__":
    sys.exit(main())
