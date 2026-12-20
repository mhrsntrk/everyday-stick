# Memo inbox

A small receiver for everyday-stick voice memos. It runs on a machine on your home network,
transcribes each memo locally with [whisper.cpp](https://github.com/ggml-org/whisper.cpp), and
writes one Markdown note per memo with the audio embedded, for example into an Obsidian vault.
Nothing goes to a cloud service.

```
stick ──home Wi-Fi──▶ memo_inbox.py :8770 ──▶ store/audio/*.opus
                            │
                            └─ ffmpeg → whisper.cpp (+ Silero VAD) → NOTES/2026-12-20 2253 memo 022.md
                                                                     NOTES/audio/2026-12-20 2253 memo 022.ogg
```

Away from home the stick keeps memos queued (about 14 minutes of recording) and uploads them the
next time it joins a saved network that can reach the server.

## Requirements

Linux with Python 3.10 or later, ffmpeg, cmake and a C++ compiler. A multi-core x86 or ARM machine
transcribes a short memo in about 20 seconds with the large-v3-turbo model, most of it model load.

## Install

```sh
sudo apt-get install -y ffmpeg cmake build-essential
mkdir -p ~/memo-inbox && cd ~/memo-inbox
git clone --depth 1 https://github.com/ggml-org/whisper.cpp.git
cd whisper.cpp
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
bash ./models/download-ggml-model.sh large-v3-turbo-q5_0   # multilingual, auto-detects language
bash ./models/download-vad-model.sh silero-v5.1.2          # skips silence
cd .. && cp /path/to/everyday-stick/server/memo_inbox.py .

mkdir -p ~/.config/memo-inbox && (umask 077; openssl rand -hex 24 > ~/.config/memo-inbox/token)
mkdir -p ~/.config/systemd/user && cp /path/to/everyday-stick/server/memo-inbox.service ~/.config/systemd/user/
# edit MEMO_NOTES_DIR in the unit if your notes live elsewhere
systemctl --user daemon-reload && systemctl --user enable --now memo-inbox
sudo loginctl enable-linger "$USER"                        # keep it running when logged out
curl -s localhost:8770/healthz
```

If the machine runs a firewall, allow the port from your home network only, for example
`sudo ufw allow from 192.168.1.0/24 to any port 8770 proto tcp`.

## Point the stick at it

On the stick's serial console (the token is the contents of `~/.config/memo-inbox/token`):

```
cfg set memo_url http://<server-lan-ip>:8770/ingest
cfg set memo_token <token>
```

Give the server a fixed address in your router (a DHCP reservation) so the URL keeps working.

## Behaviour

- Every request needs `Authorization: Bearer <token>`; anything else gets `401`.
- A memo is answered `202` as soon as it is stored, then transcribed in the background, one at a
  time. Unfinished work resumes after a restart.
- A resent memo (same device, take number and creation time) is answered `200` and ignored.
- Silent memos get `(no speech detected)` instead of the phrases Whisper invents for silence.
- If transcription fails, the note is still written with the error and the audio.

Settings are environment variables, listed at the top of `memo_inbox.py`.

## Security

The receiver speaks plain HTTP and is meant for a trusted home network: the token travels
unencrypted on that network. Do not expose the port to the internet. To upload from anywhere,
put it behind HTTPS with a certificate from a public CA (the stick rejects self-signed ones).
