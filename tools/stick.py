#!/usr/bin/env python3
"""Host tool for everyday-stick over USB-Serial/JTAG.

  stick.py cmd "stat" ["key b tap" ...]     run CLI commands, print output
  stick.py shot out.png [--scale 3]          framebuffer -> PNG
  stick.py run script.txt                    one command per line; 'shot <file>' and 'sleep <s>' allowed
  stick.py log [seconds]                     print device output
  stick.py sync-time                         set device clock from host
"""
import base64, re, os, struct, sys, time, zlib, glob
import serial

def find_port():
    env = os.environ.get("STICK_PORT")
    if env: return env
    for p in sorted(glob.glob("/dev/cu.usbmodem*")):
        if "1101" in p or True:
            return p
    sys.exit("no stick port")

def open_port():
    s = serial.Serial()
    s.port = find_port(); s.baudrate = 115200; s.timeout = 0.2
    s.dtr = True; s.rts = True   # both asserted on open = no EN pulse on USB-Serial/JTAG
    s.open()
    time.sleep(0.05)
    s.reset_input_buffer()
    return s

_pending = b""   # bytes read past an #END: async lines printed right after it share the USB packet

def _lines(s):
    """Yield complete lines from the port, keeping partial data between calls."""
    global _pending
    chunk = s.read(4096)
    if chunk: _pending += chunk
    while b"\n" in _pending:
        l, _pending = _pending.split(b"\n", 1)
        yield l.decode(errors="replace").rstrip("\r")

def run_cmd(s, line, timeout=15.0):
    s.write((line + "\n").encode()); s.flush()
    out, t0 = [], time.time()
    while time.time() - t0 < timeout:
        for l in _lines(s):
            if l == "#END":
                return out
            out.append(l)
    out.append("#TIMEOUT")
    return out

def drain(s, secs):
    """Print whatever arrives for secs seconds (async #EVT lines between commands)."""
    t_end = time.time() + secs
    while time.time() < t_end:
        for l in _lines(s): print(l)

def png_write(path, w, h, rgb, scale=1):
    W, H = w * scale, h * scale
    raw = bytearray()
    for y in range(H):
        raw.append(0)
        row = rgb[(y // scale) * w * 3:((y // scale) + 1) * w * 3]
        if scale == 1:
            raw += row
        else:
            for x in range(w):
                raw += row[x * 3:x * 3 + 3] * scale
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))

B64 = re.compile(r"^[A-Za-z0-9+/]+={0,2}$")

def decode_shot(lines):
    i = next(k for k, l in enumerate(lines) if l.startswith("#SHOT"))
    _, w, h, _fmt = lines[i].split()
    w, h = int(w), int(h)
    total = w * h * 2
    full, last = 720, ((total % 540) + 2) // 3 * 4 or 720   # 540-byte chunks -> 720 base64 chars
    # Async log lines can land between (or inside) base64 rows: keep only well-formed rows.
    rows = [l for l in lines[i + 1:] if B64.match(l) and len(l) in (full, last)]
    data = b"".join(base64.b64decode(l) for l in rows)
    if len(data) != total:
        raise ValueError(f"shot incomplete: {len(data)}/{total} bytes")
    rgb = bytearray()
    for k in range(0, len(data), 2):
        v = data[k] | (data[k + 1] << 8)
        r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
        rgb += bytes(((r * 527 + 23) >> 6, (g * 259 + 33) >> 6, (b * 527 + 23) >> 6))
    return w, h, rgb, [l for l in lines[:i]]

def shot(s, path, scale=3):
    for attempt in range(4):
        lines = run_cmd(s, "shot", timeout=20)
        try:
            w, h, rgb, pre = decode_shot(lines)
            break
        except (ValueError, StopIteration) as e:
            print(f"#RETRY shot ({e})")
            time.sleep(0.3); s.reset_input_buffer()
    else:
        print(f"#FAIL shot {path}"); return
    png_write(path, w, h, rgb, scale)
    for l in pre: print(l)
    print(f"saved {path}")

def main():
    if len(sys.argv) < 2: print(__doc__); return
    op = sys.argv[1]
    s = open_port()
    if op == "cmd":
        for line in sys.argv[2:]:
            for l in run_cmd(s, line): print(l)
        drain(s, 0.3)
    elif op == "shot":
        scale = 3
        if "--scale" in sys.argv: scale = int(sys.argv[sys.argv.index("--scale") + 1])
        shot(s, sys.argv[2], scale)
    elif op == "run":
        for line in open(sys.argv[2]):
            line = line.strip()
            if not line or line.startswith("#"): continue
            if line.startswith("shot "): shot(s, line.split()[1]); continue
            if line.startswith("sleep "): drain(s, float(line.split()[1])); continue
            if line == "sync-time": line = f"time {int(time.time())}"   # restore the host clock mid-script
            print(f"> {line}")
            for l in run_cmd(s, line): print(l)
    elif op == "log":
        t = float(sys.argv[2]) if len(sys.argv) > 2 else 5
        t0 = time.time()
        while time.time() - t0 < t:
            d = s.read(4096)
            if d: sys.stdout.write(d.decode(errors="replace")); sys.stdout.flush()
    elif op == "sync-time":
        for l in run_cmd(s, f"time {int(time.time())}"): print(l)
    s.close()

if __name__ == "__main__":
    main()
