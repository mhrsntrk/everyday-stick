# MEMO upload request format

The stick records voice memos offline and uploads each pending take to a URL you
configure. This file is the contract for the server. A reference server that
transcribes locally with whisper.cpp and writes Markdown notes (for example into an
Obsidian vault) is in [`server/`](../server/README.md).

## Settings (serial CLI)

```
cfg set memo_url http://192.168.1.20:8770/ingest  # required; http:// or https://
cfg set memo_token <secret>                        # optional; sent as a Bearer token
cfg seti memo_keep 1                               # 1 (default) keep take after upload, 0 delete it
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
Content-Type: audio/ogg
Content-Length: <bytes>
X-Take-Name: 007                        (3-digit take number, never reused on this device)
X-Take-Duration-Ms: 14230
X-Take-Created: 2026-12-20T14:58:03Z    (UTC; omitted when the clock was not set)
X-Take-Format: opus
X-Device: everyday-stick
User-Agent: everyday-stick

<the .opus file>
```

Take numbers come from a persistent counter, so with `memo_keep=0` a deleted take's
number is not handed out again. Treat `X-Take-Name` plus `X-Take-Created` as the
idempotency key: a retry after a lost response sends the same take again.

## Body

The file exactly as stored on the stick: Ogg Opus (RFC 7845), mono, recorded at
16000 Hz (`OpusHead` input rate 16000, pre-skip 312), 16 kbps VBR in 20 ms frames,
about 2 KB per second; a take is capped at 120 s (~250 KB). The `OpusTags` vendor is
`everyday-stick` with two comments: `DATE=<UTC ISO 8601>` (empty when the clock was not
set) and `DURATION_MS=<n>`. ffmpeg, whisper.cpp (after `ffmpeg -ar 16000 -ac 1`), the
OpenAI API and browsers read it directly; Obsidian plays it when saved with a `.ogg`
extension.

## Response

- Any `2xx` marks the take uploaded (a `NNN.up` sidecar next to `NNN.opus`), or deletes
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
runs only while you are on the launcher, a module menu or a MEMO screen, and stops
(leaving Wi-Fi to the new app) as soon as any other app opens. If the iPhone link is
up, it gives the radio up for the upload and reconnects a few seconds after it.
