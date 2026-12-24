#!/usr/bin/env python3
"""
audio-bridge.py - LAN-Only Low-Latency WebAudio + noVNC Wrapper for Win98 VirtIO-Sound

Reads real-time 44,100 Hz 16-bit Stereo PCM from a QEMU -audiodev wav FIFO
(continuously draining so QEMU never stalls) and serves:
  - GET /            -> Fullscreen noVNC + 1-click low-latency WebAudio Sound bar
  - GET /stream.pcm  -> Raw 44.1 kHz S16_LE Stereo live PCM chunked stream
  - GET /stream.wav  -> Infinite WAV stream for VLC / <audio> clients

Binds STRICTLY to the specified LAN IP (never 0.0.0.0 or Tailscale).
"""
import os
import sys
import stat
import struct
import select
import socket
import queue
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

SAMPLE_RATE = 44100
CHANNELS = 2
BITS = 16


class AudioHub:
    def __init__(self, fifo_path: str):
        self.fifo_path = fifo_path
        self.clients = set()
        self.lock = threading.Lock()
        self.stop_ev = threading.Event()
        self.bytes_read = 0
        self._prepare_fifo()
        self.thread = threading.Thread(target=self._reader_loop, daemon=True)
        self.thread.start()

    def _prepare_fifo(self):
        if os.path.exists(self.fifo_path):
            if not stat.S_ISFIFO(os.stat(self.fifo_path).st_mode):
                os.unlink(self.fifo_path)
        if not os.path.exists(self.fifo_path):
            os.mkfifo(self.fifo_path, 0o600)

    def subscribe(self) -> queue.Queue:
        q = queue.Queue(maxsize=48)
        with self.lock:
            self.clients.add(q)
        return q

    def unsubscribe(self, q: queue.Queue):
        with self.lock:
            self.clients.discard(q)

    def _broadcast(self, chunk: bytes):
        with self.lock:
            dead = []
            for q in self.clients:
                try:
                    q.put_nowait(chunk)
                except queue.Full:
                    try:
                        q.get_nowait()
                        q.put_nowait(chunk)
                    except Exception:
                        dead.append(q)
            for q in dead:
                self.clients.discard(q)

    def _reader_loop(self):
        # Open O_RDWR so open() never blocks before QEMU attaches and EOF never loops tightly.
        fd = os.open(self.fifo_path, os.O_RDWR | os.O_NONBLOCK)
        header_skip = 44
        leftover = b""
        try:
            while not self.stop_ev.is_set():
                r, _, _ = select.select([fd], [], [], 0.25)
                if not r:
                    continue
                try:
                    data = os.read(fd, 4096)
                except BlockingIOError:
                    continue
                if not data:
                    continue
                if header_skip > 0:
                    if len(data) <= header_skip:
                        header_skip -= len(data)
                        continue
                    data = data[header_skip:]
                    header_skip = 0
                # Keep 4-byte stereo S16 frame alignment
                if leftover:
                    data = leftover + data
                    leftover = b""
                rem = len(data) & 3
                if rem:
                    leftover = data[-rem:]
                    data = data[:-rem]
                if data:
                    self.bytes_read += len(data)
                    self._broadcast(data)
        finally:
            os.close(fd)


def build_index_html(vnc_host: str, novnc_port: int) -> bytes:
    vnc_url = f"http://{vnc_host}:{novnc_port}/vnc.html?autoconnect=true&resize=scale"
    html = f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>Windows 98 SE — Pure VirtIO + VirGL 3D + Audio</title>
<style>
  html, body {{ margin: 0; padding: 0; width: 100%; height: 100%; overflow: hidden; background: #111; font-family: system-ui, sans-serif; }}
  #vnc {{ width: 100%; height: 100%; border: 0; display: block; }}
  #bar {{
    position: fixed; top: 8px; right: 12px; z-index: 9999;
    display: flex; align-items: center; gap: 8px;
    background: rgba(20, 24, 30, 0.88); color: #eee;
    padding: 6px 12px; border-radius: 999px; border: 1px solid rgba(255,255,255,0.18);
    box-shadow: 0 4px 14px rgba(0,0,0,0.45); font-size: 13px;
  }}
  #btn {{
    background: #2563eb; color: #fff; border: 0; border-radius: 999px;
    padding: 5px 12px; cursor: pointer; font-weight: 600; font-size: 12px;
  }}
  #btn.on {{ background: #16a34a; }}
  #vol {{ width: 76px; accent-color: #38bdf8; cursor: pointer; }}
  #st {{ color: #94a3b8; font-size: 11px; min-width: 64px; }}
</style>
</head>
<body>
<div id="bar">
  <button id="btn">Enable Sound</button>
  <input id="vol" type="range" min="0" max="1" step="0.02" value="0.85" title="Volume">
  <span id="st">Muted</span>
</div>
<iframe id="vnc" src="{vnc_url}" allow="clipboard-read; clipboard-write"></iframe>
<script>
const btn = document.getElementById('btn');
const vol = document.getElementById('vol');
const st  = document.getElementById('st');
let ctx = null, gain = null, ctrl = null, playing = false;

vol.addEventListener('input', () => {{
  if (gain) gain.gain.value = parseFloat(vol.value);
}});

async function startAudio() {{
  ctx = new (window.AudioContext || window.webkitAudioContext)({{ sampleRate: 44100 }});
  await ctx.resume();
  gain = ctx.createGain();
  gain.gain.value = parseFloat(vol.value);
  gain.connect(ctx.destination);
  ctrl = new AbortController();
  playing = true;
  btn.textContent = 'Mute Sound';
  btn.classList.add('on');
  st.textContent = 'Live 44.1k';

  let nextTime = ctx.currentTime + 0.06;
  let rem = new Uint8Array(0);
  try {{
    const resp = await fetch('/stream.pcm', {{ signal: ctrl.signal, cache: 'no-store' }});
    const reader = resp.body.getReader();
    while (playing) {{
      const {{ value, done }} = await reader.read();
      if (done) break;
      if (!value || value.length === 0) continue;
      let buf = value;
      if (rem.length > 0) {{
        buf = new Uint8Array(rem.length + value.length);
        buf.set(rem, 0); buf.set(value, rem.length);
        rem = new Uint8Array(0);
      }}
      const align = buf.length & ~3;
      if (align < buf.length) rem = buf.slice(align);
      if (align === 0) continue;
      const frames = align >> 2;
      const ab = ctx.createBuffer(2, frames, 44100);
      const chL = ab.getChannelData(0), chR = ab.getChannelData(1);
      const dv = new DataView(buf.buffer, buf.byteOffset, align);
      for (let i = 0; i < frames; i++) {{
        chL[i] = dv.getInt16(i * 4, true) / 32768.0;
        chR[i] = dv.getInt16(i * 4 + 2, true) / 32768.0;
      }}
      const now = ctx.currentTime;
      if (nextTime < now + 0.015 || nextTime > now + 0.30) nextTime = now + 0.05;
      const src = ctx.createBufferSource();
      src.buffer = ab;
      src.connect(gain);
      src.start(nextTime);
      nextTime += ab.duration;
    }}
  }} catch (e) {{
    if (playing) st.textContent = 'Reconnecting';
  }}
}}

function stopAudio() {{
  playing = false;
  if (ctrl) {{ ctrl.abort(); ctrl = null; }}
  if (ctx) {{ ctx.close(); ctx = null; gain = null; }}
  btn.textContent = 'Enable Sound';
  btn.classList.remove('on');
  st.textContent = 'Muted';
}}

btn.addEventListener('click', () => {{
  if (playing) stopAudio(); else startAudio();
}});
</script>
</body>
</html>
"""
    return html.encode("utf-8")


def wav_stream_header() -> bytes:
    byte_rate = SAMPLE_RATE * CHANNELS * (BITS // 8)
    block_align = CHANNELS * (BITS // 8)
    return struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF", 0x7FFFFFFF, b"WAVE",
        b"fmt ", 16, 1, CHANNELS, SAMPLE_RATE, byte_rate, block_align, BITS,
        b"data", 0x7FFFFF00,
    )


def make_handler(hub: AudioHub, index_html: bytes):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            pass

        def do_GET(self):
            if self.path in ("/", "/index.html", "/win98.html"):
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(index_html)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(index_html)
                return

            if self.path in ("/stream.pcm", "/stream.wav"):
                is_wav = (self.path == "/stream.wav")
                self.send_response(200)
                self.send_header("Content-Type", "audio/wav" if is_wav else "application/octet-stream")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Connection", "close")
                self.end_headers()
                q = hub.subscribe()
                silence = b"\x00" * 1764  # 10 ms stereo S16 silence keepalive while guest is quiet
                try:
                    if is_wav:
                        self.wfile.write(wav_stream_header())
                        self.wfile.flush()
                    while not hub.stop_ev.is_set():
                        try:
                            chunk = q.get(timeout=0.05)
                        except queue.Empty:
                            chunk = silence
                        self.wfile.write(chunk)
                        self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError, OSError):
                    pass
                finally:
                    hub.unsubscribe(q)
                return

            if self.path == "/health":
                body = f"ok bytes={hub.bytes_read}\n".encode()
                self.send_response(200)
                self.send_header("Content-Type", "text/plain")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            self.send_error(404)

    return Handler


def main():
    if len(sys.argv) < 5:
        print("Usage: audio-bridge.py <bind_ip> <audio_port> <novnc_port> <fifo_path>", file=sys.stderr)
        sys.exit(2)
    bind_ip = sys.argv[1]
    audio_port = int(sys.argv[2])
    novnc_port = int(sys.argv[3])
    fifo_path = sys.argv[4]

    if bind_ip in ("0.0.0.0", "::", ""):
        print("Refusing to bind audio-bridge to wildcard address!", file=sys.stderr)
        sys.exit(1)

    hub = AudioHub(fifo_path)
    html = build_index_html(bind_ip, novnc_port)
    srv = ThreadingHTTPServer((bind_ip, audio_port), make_handler(hub, html))
    srv.daemon_threads = True
    print(f"[audio-bridge] Listening strictly on http://{bind_ip}:{audio_port}/ (FIFO={fifo_path})", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        hub.stop_ev.set()
        srv.server_close()


if __name__ == "__main__":
    main()
