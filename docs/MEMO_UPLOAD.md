# MEMO upload request format

The stick records voice memos offline and uploads each pending take to a URL you
configure. The server (for example a Worker that runs Whisper and writes a note
into an Obsidian inbox) is not part of the firmware; this file is its contract.

## Settings (serial CLI)

```
cfg set memo_url https://memo.example.com/ingest   # required; http:// or https://
cfg set memo_token <secret>                        # optional; sent as a Bearer token
cfg seti memo_keep 1                               # 1 (default) keep take after upload, 0 delete it
cfg set memo_fmt pcm                               # optional; see "Body" below (default: ima-adpcm)
cfg seti memo_auto 1                               # 1 (default) upload right after a take is saved
wifi add <ssid> <pass>                             # uploads use saved networks only
```

HTTPS servers must present a certificate that chains to a root in the ESP-IDF
certificate bundle (any public CA, including Cloudflare). Self-signed certificates
are rejected.

## Request

One `POST` per take, in take-number order:

```
POST <memo_url>
Authorization: Bearer <memo_token>      (omitted when memo_token is unset)
Content-Type: audio/wav
Content-Length: <bytes>
X-Take-Name: 007                        (3-digit take number, never reused on this device)
X-Take-Duration-Ms: 14230
X-Take-Created: 2026-12-20T14:58:03Z    (UTC; omitted when the clock was not set)
X-Take-Format: ima-adpcm | pcm16
X-Device: everyday-stick
User-Agent: everyday-stick

<the WAV file>
```

Take numbers come from a persistent counter, so with `memo_keep=0` a deleted take's
number is not handed out again. Treat `X-Take-Name` plus `X-Take-Created` as the
idempotency key: a retry after a lost response sends the same take again.

## Body

- **Default (`X-Take-Format: ima-adpcm`)**: the file exactly as stored on the stick.
  RIFF/WAVE, `fmt ` format tag `0x0011` (IMA ADPCM), mono, 16000 Hz, 4 bits per
  sample, block align 512 bytes, 1017 samples per block, a `fact` chunk with the
  exact sample count, and (when the clock was set) a `LIST`/`INFO`/`ICRD` chunk with
  the same UTC timestamp. About 8 KB per second; a take is capped at 120 s (~0.95 MB).
  ffmpeg decodes it natively (`adpcm_ima_wav`), so `ffmpeg -i take.wav -ar 16000 -ac 1 out.wav`
  or any ffmpeg-backed Whisper pipeline accepts it.
- **`memo_fmt=pcm` (`X-Take-Format: pcm16`)**: the stick decodes on the fly and sends a
  plain 44-byte-header PCM WAV, 16-bit little-endian, mono, 16000 Hz (4x larger,
  ~32 KB/s). Use this when the transcriber cannot read ADPCM (for example a Worker
  that hands raw bytes to a Whisper model without ffmpeg).

## Response

- Any `2xx` marks the take uploaded (a `NNN.up` sidecar next to `NNN.wav`), or deletes
  it when `memo_keep=0`. The response body is ignored.
- Any other status leaves the take queued for the next pass. `401`, `403`, `404`
  and transport errors stop the pass (the remaining takes would get the same answer);
  other statuses (for example `500`) move on to the next take.
- The stick waits up to 15 s for the server, so a server that transcribes synchronously
  should answer within that time or reply `202` and transcribe in the background.

## When uploads run

- After a take is saved, if `memo_url` is set and `memo_auto` is 1.
- On opening **MEMO > SYNC**, and on **A SYNC** there.
- `memo up` on the serial CLI.

Each pass joins a saved Wi-Fi network, uploads, then turns Wi-Fi off again. A pass
continues while you are on the launcher or a module menu, and stops (leaving Wi-Fi
to the new app) as soon as any non-MEMO app opens.

## Minimal Worker sketch

```js
export default {
  async fetch(req, env) {
    if (req.method !== "POST") return new Response("POST only", { status: 405 });
    if (req.headers.get("Authorization") !== `Bearer ${env.MEMO_TOKEN}`) return new Response("no", { status: 401 });
    const name = req.headers.get("X-Take-Name");
    const created = req.headers.get("X-Take-Created") ?? new Date().toISOString();
    const wav = await req.arrayBuffer();
    await env.MEMOS.put(`${created}-${name}.wav`, wav);   // transcribe later from R2
    return new Response("ok", { status: 202 });
  },
};
```
