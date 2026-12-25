#!/usr/bin/env python3
"""What the other side of a held call hears, on 127.0.0.1 only.

Usage: python window_hold_music.py [path of sosip.exe]   (default: build/sosip.exe)

Starts the window with a throwaway profile and plays the other side of the
call (the Peer of window_recording.py): the sound that arrives there is
compared with the music file. Nothing of it reaches the speakers; what the
Listen button plays there is a hum of 25 Hz. It runs beside an open sosip. Exit code 0 when every check passes.
"""
import array
import http.client
import json
import math
import os
import sys
import tempfile
import time
import wave
from pathlib import Path

import window_recording as wr

ROOT = Path(__file__).resolve().parents[2]
RATE = wr.RATE
# Ports of its own: both tests may run at the same time.
wr.SIP_PORT, wr.RTP_PORT = 5075, 40020


def from_alaw(code: int) -> int:
    code ^= 0x55
    exponent, mantissa = (code >> 4) & 7, code & 0x0F
    v = (mantissa << 4) + 8
    if exponent:
        v = (v + 0x100) << (exponent - 1)
    return v if code & 0x80 else -v


def likeness(a, b) -> float:
    """1: the same sound, whatever its loudness; 0: nothing in common."""
    power = math.sqrt(sum(x * x for x in a) * sum(y * y for y in b))
    return sum(x * y for x, y in zip(a, b)) / power if power else 0.0


def place_in(heard, music) -> tuple[float, float]:
    """Where in the looped music the second of sound begins, and the likeness."""
    looped = music + music[:RATE]
    probe = heard[:240]
    best = max(range(len(music)), key=lambda at: likeness(probe, looped[at:at + 240]))
    return best / RATE, likeness(heard[:RATE], looped[best:best + RATE])


def main() -> int:
    exe = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "build" / "sosip.exe").resolve()
    failures = []

    def check(ok, name):
        print(("PASS " if ok else "FAIL ") + name, flush=True)
        if not ok:
            failures.append(name)

    with tempfile.TemporaryDirectory(prefix="sosip-moh-", ignore_cleanup_errors=True) as appdata:
        folder = Path(appdata) / "Музыка"
        folder.mkdir()
        # 1.5 s, 44.1 kHz, stereo: 500 Hz growing into 900 Hz, so every place in it is different.
        tune = folder / "Моя мелодия.wav"
        rate, length = 44100, 1.5
        samples = array.array("h")
        for i in range(int(rate * length)):
            t = i / rate
            v = int(9000 * math.sin(2 * math.pi * (500 * t + 400 * t * t / (2 * length))))
            samples.extend((v, v))
        with wave.open(str(tune), "wb") as w:
            w.setnchannels(2), w.setsampwidth(2), w.setframerate(rate)
            w.writeframes(samples.tobytes())
        own = [9000 * math.sin(2 * math.pi * (500 * i / RATE + 400 * (i / RATE) ** 2 / (2 * length)))
               for i in range(int(RATE * length))]
        hum = folder / "hum.wav"
        with wave.open(str(hum), "wb") as w:
            w.setnchannels(1), w.setsampwidth(2), w.setframerate(RATE)
            w.writeframes(array.array("h", (int(9000 * math.sin(2 * math.pi * 25 * i / RATE))
                                            for i in range(RATE * 2))).tobytes())
        copies = Path(appdata) / "sosip" / "hold_music"  # where the window keeps the chosen file
        broken = folder / "broken.mp3"
        broken.write_bytes(b"this is not music " * 500)
        with wave.open(str(exe.parent / "assets" / "ui" / "hold_music.wav"), "rb") as w:
            built_in = list(array.array("h", w.readframes(RATE * 5)))

        peer = wr.Peer()
        window = wr.start_window(exe, appdata, auto_record=True, hold_music_file=str(folder / "gone.mp3"))
        control_file = Path(appdata) / "sosip" / "control.json"

        def ask(command, **args):
            c = json.loads(control_file.read_text())
            conn = http.client.HTTPConnection(wr.HOST, c["port"], timeout=15)
            conn.request("POST", "/", json.dumps({"command": command, "args_json": json.dumps(args)}),
                         {"Authorization": "Bearer " + c["token"], "Content-Type": "application/json"})
            return json.loads(conn.getresponse().read())

        def until(condition, seconds=8.0):
            end = time.time() + seconds
            while time.time() < end:
                try:
                    if condition():
                        return True
                except (OSError, ValueError):
                    pass
                time.sleep(0.05)
            return False

        status = lambda key: ask("status")[key]
        press = lambda action: ask("press", action=action)
        loaded = lambda: status("hold_music")["ready"] and not status("hold_music")["loading"]

        def heard(seconds):
            """What arrives at the other side from now on."""
            time.sleep(0.2)
            peer.rtp_in.clear()
            time.sleep(seconds)
            return [from_alaw(b) for _, payload in list(peer.rtp_in) for b in payload]

        def hold(on):
            press("hold")
            return until(lambda: status("on_hold") == on, 3)

        try:
            if not until(lambda: status("engine_running")):
                print("FAIL the window did not start")
                return 1
            check(until(loaded), "music is on without any settings")
            music = status("hold_music")
            check("gone.mp3" in music["error"] and music["file"].endswith("gone.mp3"),
                  "a missing file is named, the built-in melody is used")
            ask("account_action", action="new")
            ask("account_card", login="alice", server=wr.HOST, port=str(wr.SIP_PORT), transport="udp",
                password="test-password", submit=True)
            check(until(lambda: status("registered")), "registered with the test server")
            ask("set_number", number="100")
            press("call")
            check(until(lambda: status("call_state") == "Connected"), "the call is answered")
            time.sleep(1.0)
            microphone = heard(1.2)

            # 1. The built-in melody.
            offers = len(peer.offers)
            check(hold(True), "the call is on hold")
            sound = heard(1.4)
            at, like = place_in(sound, built_in)
            print(f"     melody from {at:.2f} s, likeness {like:.3f}; the microphone before: {place_in(microphone, built_in)[1]:.3f}")
            check(like > 0.97 and at < 1.0, "the other side hears the built-in melody from its start")
            check(len(peer.offers) == offers, "the server is not told: it would play its own")
            check(hold(False), "the call goes on")
            check(place_in(heard(1.2), built_in)[1] < 0.5, "the music stops with the hold")

            # 2. A file of one's own, chosen during a call.
            check(not ask("hold_music", file=str(folder / "none.mp3")).get("ok"), "a file that is not there is refused")
            check(ask("hold_music", file=str(tune)).get("ok")
                  and until(lambda: status("hold_music")["file"] == str(copies / tune.name)),
                  "a file of one's own is taken, as a copy")
            tune.unlink()
            check(status("hold_music")["error"] == "", "and the old error is gone")
            check(press("mute").get("ok") and until(lambda: status("muted"), 2), "the microphone is muted")
            hold(True)
            sound = heard(4.2)
            first, second, third = (place_in(sound[int(RATE * s):], own) for s in (0.0, 1.0, 3.0))
            print(f"     at {first}, {second}, {third}")
            check(min(first[1], second[1], third[1]) > 0.97, "it is heard all the same")
            check(abs((first[0] + 1.0 - second[0] + 0.75) % 1.5 - 0.75) < 0.02
                  and abs((first[0] + 3.0 - third[0] + 0.75) % 1.5 - 0.75) < 0.02, "over and over, without a gap")
            press("mute")
            hold(False)

            # 3. A file that is not music.
            ask("hold_music", file=str(broken))
            check(until(lambda: "broken.mp3" in status("hold_music")["error"]), "a file that cannot be played is reported")
            check(until(loaded) and status("hold_music")["file"] == str(copies / tune.name)
                  and [f.name for f in copies.iterdir()] == [tune.name], "and the music stays as it was")
            hold(True)
            check(place_in(heard(1.2), own)[1] > 0.97, "the old music still plays")
            hold(False)

            # 4. Without music the server is told, as before.
            ask("hold_music", enabled=False)
            until(lambda: not status("hold_music")["ready"])
            hold(True)
            check(until(lambda: peer.offers[-1] == "sendonly", 3) and not heard(0.8), "music off: SIP hold, no sound")
            # Music switched on during such a hold waits for the next one.
            ask("hold_music", enabled=True, file="")
            until(loaded)
            check(not heard(0.6), "a running hold does not change")
            check([f.name for f in copies.iterdir()] == [tune.name], "the copy stays: it may be the only one")
            hold(False)
            check(until(lambda: peer.offers[-1] == "sendrecv", 3), "and ends as it began")

            # 5. Hung up on hold; the next call is an ordinary one.
            hold(True)
            time.sleep(0.5)
            press("hangup")
            until(lambda: status("call_state") == "Idle")
            entry = ask("history")["entries"][0]
            press("call") if status("number") else (ask("set_number", number="100"), press("call"))
            until(lambda: status("call_state") == "Connected")
            time.sleep(0.5)
            check(not status("on_hold") and place_in(heard(1.2), built_in)[1] < 0.5, "a new call has no music")
            press("hangup")

            # 6. Listening to it in Settings.
            listening = lambda: status("hold_music")["listening"]
            until(lambda: status("call_state") == "Idle")
            other = folder / "other"
            other.mkdir()
            for name, sound, expected in ((tune.name.upper(), hum, "Моя мелодия (2).WAV"),
                                          ("МОЯ мелодия.wav", copies / tune.name, tune.name)):
                (other / name).write_bytes(sound.read_bytes())
                ask("hold_music", file=str(other / name))
                check(until(lambda: status("hold_music")["file"].lower() == str(copies / expected).lower())
                      and Path(status("hold_music")["file"]).read_bytes() == sound.read_bytes(),
                      f"a file of the same name: {expected}")
                time.sleep(0.2)
            check(len(list(copies.iterdir())) == 2, "one copy of each")
            check("network" in ask("hold_music", file=r"\\127.0.0.1\none\a.mp3").get("error", "")
                  and "network" in ask("recording_settings", folder="//127.0.0.1/none").get("error", ""),
                  "a network path is refused here")
            ask("hold_music", file=str(hum))
            until(lambda: status("hold_music")["file"] == str(copies / "hum.wav"))
            ask("hold_music", enabled=False)
            began = time.time()
            check(ask("hold_music", listen=True).get("ok") and until(listening, 3), "Listen plays it, with the switch off too")
            check(until(lambda: not listening(), 6) and time.time() - began > 1.5, "it ends by itself")
            ask("hold_music", listen=True)
            until(listening, 3)
            ask("hold_music", listen=False)
            check(until(lambda: not listening(), 0.5), "Stop stops it")
            ask("hold_music", listen=True)
            until(listening, 3)
            ask("set_number", number="100")
            press("call")
            check(until(lambda: status("call_state") == "Connected") and not listening(), "a call stops it")
            check(not ask("hold_music", listen=True).get("ok"), "and it does not start in a call")
            press("hangup")
            until(lambda: status("call_state") == "Idle")

            # 7. The program is started again, the original is gone. A file
            #    chosen by an older version, which did not copy it, is copied.
            older = folder / "older.wav"
            hum.rename(older)
            for name, expected in ((str(copies / "hum.wav"), "hum.wav"), (str(older), "older.wav")):
                window.terminate()
                window.wait()
                control_file.unlink()
                settings_file = Path(appdata) / "sosip" / "settings.json"
                settings_file.write_text(json.dumps({**json.loads(settings_file.read_text(encoding="utf-8")),
                                                     "hold_music": True, "hold_music_file": name}))
                window = wr.start_window(exe, appdata)
                check(until(lambda: loaded() and status("hold_music")["file"] == str(copies / expected))
                      and status("hold_music")["error"] == "", f"after a restart: {expected}")

            # 8. The recording of the first call.
            left, right = wr.read(entry["recording"])
            seconds = lambda s: sum(max(map(abs, s[a:a + 800])) == 0 for a in range(0, len(s) - 799, 800)) / 10
            print(f"     recording {len(left) / RATE:.1f} s, silent: left {seconds(left)} s, right {seconds(right)} s, "
                  f"the other side heard for {wr.tone_seconds(right, wr.BEFORE)} s")
            loudest = max(likeness(left[a:a + 4000], own[a % 100:4000 + a % 100]) for a in range(0, len(left) - 4000, 4000))
            check(seconds(left) >= 9 and seconds(right) >= 9 and loudest < 0.5, "the hold is silence there, not music")
            check(wr.tone_seconds(right, wr.BEFORE) >= 3, "the talk around it is there")
        except (OSError, ValueError, KeyError, IndexError, wave.Error, AssertionError) as e:
            check(False, f"the window stopped answering: {type(e).__name__}: {e}")
        finally:
            if window.poll() is None:
                window.terminate()
            window.wait()
            peer.sip.close()
            peer.rtp.close()
    print("FAILED: " + ", ".join(failures) if failures else "PASS: all hold music checks")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
