# SPDX-License-Identifier: GPL-3.0-only
"""Feed the clock comparator monotonic reports from a private, silent mpv."""
import json
import pathlib
import socket
import subprocess
import tempfile
import time
import wave


def capture(duration):
    if duration < 8000:
        raise ValueError("Use an eight-second or longer fixture for the mpv test")
    with tempfile.TemporaryDirectory() as tmp:
        name = str(pathlib.Path(tmp) / "lyrics.sock")
        path = str(pathlib.Path(tmp) / "clock.wav")
        with wave.open(path, "wb") as audio:
            audio.setparams((1, 2, 8000, 0, "NONE", ""))
            audio.writeframes(bytes(duration * 16))
        cmd = ["mpv", "--no-config", "--load-scripts=no", "--pause", "--ao=null",
               "--no-video", "--really-quiet", "--keep-open=yes", "--input-ipc-server=" + name,
               path]
        proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        try:
            with socket.socket(socket.AF_UNIX) as sock:
                sock.settimeout(3)
                for _ in range(300):
                    try:
                        sock.connect(name)
                        break
                    except (FileNotFoundError, ConnectionRefusedError):
                        if proc.poll() is not None:
                            raise RuntimeError("mpv exited during startup")
                        time.sleep(.01)
                else:
                    raise TimeoutError("mpv did not start")
                with sock.makefile("rb") as stream:
                    return reports(sock, stream, duration)
        finally:
            proc.terminate()
            try:
                proc.wait(3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()


def reports(sock, stream, duration):
    def command(*args):
        sock.sendall((json.dumps({"command": args, "request_id": 1}) + "\n").encode())
        while True:
            data = json.loads(stream.readline())
            if data.get("request_id") == 1:
                if data["error"] != "success" and args[0] != "get_property":
                    raise RuntimeError(data["error"])
                return data.get("data")

    for _ in range(300):
        if command("get_property", "time-pos") is not None:
            break
        time.sleep(.01)
    else:
        raise TimeoutError("No playback position from mpv")
    trace = []
    clock = lambda: time.monotonic_ns() // 1000000
    for start, running, span in [(3.6, True, 900), (None, False, 350), (None, True, 450),
                                 (duration / 1000 - 2, True, 600), (1.5, True, 600)]:
        if start is not None:
            command("seek", start, "absolute+exact")
        command("set_property", "pause", not running)
        end = clock() + span
        positions = []
        while clock() < end:
            value = command("get_property", "time-pos")
            if value is not None:
                pos = round(value * 1000)
                positions.append(pos)
                trace.append([clock(), pos, running])
            time.sleep(.016)
        if len(positions) < 4 or (positions[-1] - positions[1] < span / 2 if running
                                  else abs(positions[-1] - positions[1]) > 20):
            raise RuntimeError(f"mpv clock stalled or unstable at {start} playing={running} {positions[:2]}..{positions[-2:]}")
        if start is not None and abs(positions[-1] - (start * 1000 + span)) > 300:
            raise RuntimeError("mpv seek failed")
    return trace
