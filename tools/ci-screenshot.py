#!/usr/bin/env python3
"""End-to-end check that a build really runs, used by CI on Windows and macOS (no GPU needed with a
software OpenGL driver):

  1. makes a short test stream with ffmpeg and serves it from a local web server,
  2. starts the app on it (TV_DEBUG_HLS: through the ad-block proxy) and anonymously joins a Twitch chat,
  3. saves screenshots (TV_DEBUG_DUMP) and converts them to PNG,
  4. fails if no screenshot was written or the video area is a single color (nothing rendered).

    ci-screenshot.py --app path/to/twitch-viewer --out shots [--ffmpeg ffmpeg] [--channel twitch]
"""
import argparse
import functools
import http.server
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from datetime import datetime, timedelta, timezone


class LiveHandler(http.server.SimpleHTTPRequestHandler):
    """Serves the segments as files, and /live.m3u8 as a live playlist: a window of the last few segments
    that moves forward in real time, like Twitch's."""
    segments = []  # (duration, file name)
    start = 0.0

    def do_GET(self):
        if self.path.split("?")[0] != "/live.m3u8":
            return super().do_GET()
        elapsed = time.monotonic() - self.start
        # Start a few segments in, so there is a live window from the first request.
        t, last = 0.0, 3
        for i, (d, _) in enumerate(self.segments):
            if t + d > elapsed + 6:
                break
            t += d
            last = i
        last = min(max(last, 3), len(self.segments) - 1)
        first = max(0, last - 4)
        base = datetime(2026, 1, 1, tzinfo=timezone.utc)
        offset = sum(d for d, _ in self.segments[:first])
        lines = ["#EXTM3U", "#EXT-X-VERSION:3", "#EXT-X-TARGETDURATION:3", f"#EXT-X-MEDIA-SEQUENCE:{first}"]
        for d, name in self.segments[first:last + 1]:
            pdt = (base + timedelta(seconds=offset)).isoformat(timespec="milliseconds").replace("+00:00", "Z")
            lines += [f"#EXT-X-PROGRAM-DATE-TIME:{pdt}", f"#EXTINF:{d:.3f},live", name]
            offset += d
        body = ("\n".join(lines) + "\n").encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/vnd.apple.mpegurl")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def read_segments(m3u8):
    out, dur = [], None
    for line in open(m3u8):
        line = line.strip()
        if line.startswith("#EXTINF:"):
            dur = float(line[8:].split(",")[0])
        elif line and not line.startswith("#") and dur is not None:
            out.append((dur, line))
            dur = None
    return out


def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    parts = data.split(b"\n", 3)  # P6, "w h", 255, pixels
    w, h = map(int, parts[1].split())
    return w, h, parts[3]


def distinct_colors(w, h, px, x0, y0, x1, y1, step=7):
    seen = set()
    for y in range(int(y0 * h), int(y1 * h), step):
        for x in range(int(x0 * w), int(x1 * w), step):
            i = (y * w + x) * 3
            seen.add(px[i:i + 3])
    return len(seen)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("--channel", default="twitch")
    ap.add_argument("--timeout", type=int, default=150)
    a = ap.parse_args()

    os.makedirs(a.out, exist_ok=True)
    work = tempfile.mkdtemp(prefix="tv-shot-")
    hls = os.path.join(work, "hls")
    os.makedirs(hls)
    subprocess.run([a.ffmpeg, "-loglevel", "error", "-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=30",
                    "-f", "lavfi", "-i", "sine=frequency=440", "-t", "90", "-c:v", "libx264", "-preset", "veryfast",
                    "-pix_fmt", "yuv420p", "-g", "60", "-c:a", "aac", "-f", "hls", "-hls_time", "2",
                    "-hls_list_size", "0", "-hls_playlist_type", "vod", os.path.join(hls, "all.m3u8")],
                   check=True)

    LiveHandler.segments = read_segments(os.path.join(hls, "all.m3u8"))
    LiveHandler.start = time.monotonic()
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(LiveHandler, directory=hls))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    port = srv.server_address[1]

    shot = os.path.join(a.out, "shot%d.ppm")
    env = dict(os.environ,
               TV_DEBUG_NAMES=a.channel,
               TV_DEBUG_HLS=f"http://127.0.0.1:{port}/live.m3u8",
               TV_DEBUG_DUMP=shot,
               TV_DEBUG_DUMP_AFTER="12,25")
    try:
        p = subprocess.run([a.app], env=env, timeout=a.timeout, capture_output=True, text=True, errors="replace")
        print(f"app exited with {p.returncode}")
        print(p.stdout[-4000:])
        print(p.stderr[-8000:])
    except subprocess.TimeoutExpired as e:
        print(f"app did not finish within {a.timeout}s")
        for s in (e.stdout, e.stderr):
            if s:
                print((s.decode(errors="replace") if isinstance(s, bytes) else s)[-8000:])
    srv.shutdown()

    ok = True
    for i in range(2):
        ppm = shot % i
        if not os.path.exists(ppm):
            print(f"missing screenshot {ppm}")
            ok = False
            continue
        subprocess.run([a.ffmpeg, "-loglevel", "error", "-y", "-i", ppm, os.path.join(a.out, f"shot{i}.png")],
                       check=True)
        shutil.move(ppm, os.path.join(work, os.path.basename(ppm)))  # keep only the PNGs in --out
        w, h, px = read_ppm(os.path.join(work, os.path.basename(ppm)))
        # The video tile is in the middle of the window; the test pattern has many colors.
        n = distinct_colors(w, h, px, 0.2, 0.25, 0.7, 0.75)
        print(f"shot{i}: {w}x{h}, {n} distinct colors in the video area")
        if n < 20:
            print("the video area looks empty")
            ok = False
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
