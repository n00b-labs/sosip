#!/usr/bin/env python3
"""Call recording and hold in a running window, on 127.0.0.1 only.

Usage: python window_recording.py [path of sosip.exe]   (default: build/sosip.exe)

Starts the window with a throwaway profile (its own APPDATA) and plays the
other side of the call itself: SIP over UDP and a quiet tone over RTP, one
pitch before the hold and another after it. Then it reads the WAV files.
The microphone is open during the calls; its sound stays in the throwaway
folder. It runs beside an open sosip (SOSIP_INSTANCE). Hold music has a test
of its own, window_hold_music.py. Exit code 0 when every check passes.
"""
import array
import ctypes
import http.client
import json
import math
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave
from ctypes import wintypes
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HOST, SIP_PORT, RTP_PORT = "127.0.0.1", 5073, 40010
RATE, FRAME = 8000, 160
BEFORE, AFTER = 400, 1000  # Hz
LOUDNESS = 60              # of 32767: it also comes out of the speakers


def alaw(sample: int) -> int:
    sign = 0x80 if sample >= 0 else 0
    v = min(abs(sample), 32767) >> 3
    exponent = max(v.bit_length() - 5, 0)
    code = (exponent << 4) | ((v >> (exponent if exponent else 1)) & 0x0F)
    return (code | sign) ^ 0x55


class Peer:
    """The SIP server and the other side of every call."""

    def __init__(self):
        self.contact, self.addr = "", None
        self.offers: list[str] = []   # directions of the INVITEs received
        self.last_invite, self.repeats = None, 0
        self.hold_answer = "recvonly"
        self.delay = 0.0              # before a re-INVITE is answered
        self.pitch = BEFORE
        self.sending = False
        self.rtp_to = None
        self.rtp_in: list[tuple[float, bytes]] = []  # arrival time, A-law sound
        self.byes = 0
        self.dialog = None
        self.sip = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sip.bind((HOST, SIP_PORT))
        self.rtp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.rtp.bind((HOST, RTP_PORT))
        for job in (self._serve, self._send_rtp, self._receive_rtp):
            threading.Thread(target=job, daemon=True).start()

    def sdp(self, direction: str) -> str:
        return (f"v=0\r\no=t 1 {len(self.offers) + 1} IN IP4 {HOST}\r\ns=-\r\nc=IN IP4 {HOST}\r\nt=0 0\r\n"
                f"m=audio {RTP_PORT} RTP/AVP 8\r\na=rtpmap:8 PCMA/8000\r\na={direction}\r\n")

    def _write(self, head, body=""):
        self.sip.sendto(("\r\n".join([*head, f"Content-Length: {len(body)}"]) + "\r\n\r\n" + body).encode(), self.addr)

    def _media(self, body: str):
        for line in body.split("\r\n"):
            if line.startswith("m=audio"):
                self.rtp_to = (HOST, int(line.split()[1]))

    def _serve(self):
        while True:
            try:
                data, addr = self.sip.recvfrom(65535)
            except ConnectionResetError:
                continue
            except OSError:
                return
            text, _, body = data.decode("latin1").partition("\r\n\r\n")
            if not text.strip():
                continue  # keep-alive
            lines = text.split("\r\n")
            get = lambda n: [x for x in lines[1:] if x.lower().startswith(n + ":")]
            first = lines[0].split(" ")
            if first[0] == "SIP/2.0":
                if int(first[1]) == 200 and "INVITE" in get("cseq")[0]:
                    self._media(body)
                    self._write([f"ACK {self.contact} SIP/2.0", f"Via: SIP/2.0/UDP {HOST}:{SIP_PORT};branch=z9hG4bKack",
                                 *get("from"), *get("to"), *get("call-id"), "CSeq: 1 ACK", "Max-Forwards: 70"])
                    self.sending = True
                continue
            method = first[0]
            if method in ("ACK", ""):
                continue
            to = get("to")[0]
            again = ";tag=" in to
            head = ["SIP/2.0 200 OK", *get("via"), *get("from"), to if again else to + ";tag=peer",
                    *get("call-id"), *get("cseq")]
            if method == "REGISTER":
                self.contact = get("contact")[0].split("<")[1].split(">")[0]
                self.addr = addr
                self._write([*head, *get("contact"), "Expires: 600"])
            elif method == "INVITE":
                offer = next((d for d in ("sendonly", "recvonly", "inactive") if f"a={d}" in body), "sendrecv")
                cseq = (get("call-id")[0], get("cseq")[0])
                if cseq == self.last_invite:
                    self.repeats += 1
                    continue  # sent again, because the answer is delayed
                self.last_invite = cseq
                self.offers.append(offer)
                self._media(body)
                held = offer != "sendrecv"
                self.sending = not held
                answer = self.sdp(self.hold_answer if held else "sendrecv")
                reply = [*head, f"Contact: <sip:x@{HOST}:{SIP_PORT}>", "Content-Type: application/sdp"]
                if again and self.delay:
                    threading.Timer(self.delay, self._write, (reply, answer)).start()
                else:
                    self._write(reply, answer)
            else:
                if method == "BYE":
                    self.byes += 1
                    self.sending = False
                self._write(head)

    def call(self):
        body = self.sdp("sendrecv")
        self._write([f"INVITE {self.contact} SIP/2.0", f"Via: SIP/2.0/UDP {HOST}:{SIP_PORT};branch=z9hG4bKin{time.time_ns()}",
                     f'From: "Caller" <sip:200@{HOST}>;tag=in', f"To: <{self.contact}>", f"Call-ID: in-{time.time_ns()}",
                     "CSeq: 1 INVITE", "Max-Forwards: 70", f"Contact: <sip:200@{HOST}:{SIP_PORT}>",
                     "Content-Type: application/sdp"], body)

    def _send_rtp(self):
        n, begin = 0, time.perf_counter()
        while True:
            samples = (int(LOUDNESS * math.sin(2 * math.pi * self.pitch * (n * FRAME + i) / RATE)) for i in range(FRAME))
            payload = bytes(alaw(s) for s in samples)
            if self.sending and self.rtp_to:
                self.rtp.sendto(struct.pack("!BBHII", 0x80, 8, n & 0xFFFF, n * FRAME, 7) + payload, self.rtp_to)
            n += 1
            time.sleep(max(0.0, begin + n * FRAME / RATE - time.perf_counter()))

    def _receive_rtp(self):
        while True:
            try:
                packet = self.rtp.recvfrom(4096)[0]
                self.rtp_in.append((time.time(), packet[12:]))
            except ConnectionResetError:
                continue
            except OSError:
                return


def read(path: str):
    with wave.open(path, "rb") as w:
        assert (w.getframerate(), w.getnchannels(), w.getsampwidth()) == (RATE, 2, 2)
        both = array.array("h", w.readframes(w.getnframes()))
    return both[0::2], both[1::2]


def tone_seconds(samples, pitch: int) -> float:
    """How long the pitch is heard, in steps of 0.1 s."""
    step, heard = RATE // 10, 0
    for at in range(0, len(samples) - step + 1, step):
        part = samples[at:at + step]
        c = sum(s * math.cos(2 * math.pi * pitch * i / RATE) for i, s in enumerate(part))
        q = sum(s * math.sin(2 * math.pi * pitch * i / RATE) for i, s in enumerate(part))
        heard += 2 * math.hypot(c, q) / step > LOUDNESS / 3
    return heard / 10


def longest_silence(samples) -> float:
    best = run = 0
    for s in samples:
        run = run + 1 if s == 0 else 0
        best = max(best, run)
    return best / RATE


def start_window(exe: Path, appdata: str, **settings) -> subprocess.Popen:
    profile = Path(appdata) / "sosip"
    if not profile.exists():  # else: started again
        profile.mkdir()
        (profile / "settings.json").write_text(json.dumps({"version": 1, "call_sounds": False, **settings}))
    return subprocess.Popen([str(exe)], env={**os.environ, "APPDATA": appdata, "SOSIP_INSTANCE": f"test{os.getpid()}"},
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def exit_window(pid: int):
    """What "Exit" in the tray menu does."""
    user32 = ctypes.windll.user32
    WM_APP_EXIT = 0x8003

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def each(hwnd, _):
        owner, name = wintypes.DWORD(), ctypes.create_unicode_buffer(64)
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        user32.GetClassNameW(hwnd, name, 64)
        if owner.value == pid and name.value == "sosipWindow":
            user32.PostMessageW(hwnd, WM_APP_EXIT, 0, 0)
        return True

    user32.EnumWindows(each, 0)


def main() -> int:
    exe = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "build" / "sosip.exe").resolve()
    failures = []

    def check(ok, name):
        print(("PASS " if ok else "FAIL ") + name, flush=True)
        if not ok:
            failures.append(name)

    with tempfile.TemporaryDirectory(prefix="sosip-rec-", ignore_cleanup_errors=True) as appdata:
        peer = Peer()
        window = start_window(exe, appdata, hold_music=False)
        control_file = Path(appdata) / "sosip" / "control.json"
        folder = Path(appdata) / "Записи звонков"
        folder.mkdir()

        def ask(command, **args):
            c = json.loads(control_file.read_text())
            conn = http.client.HTTPConnection(HOST, c["port"], timeout=15)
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
        last = lambda: ask("history")["entries"][0]

        def call():
            peer.pitch = BEFORE
            ask("set_number", number="100")
            press("call")
            return until(lambda: status("call_state") == "Connected")

        def hang_up():
            press("hangup")
            return until(lambda: status("call_state") == "Idle")

        try:
            if not until(lambda: status("engine_running")):
                print("FAIL the window did not start ")
                return 1
            ask("account_action", action="new")
            ask("account_card", login="alice", server=HOST, port=str(SIP_PORT), transport="udp",
                password="test-password", submit=True)
            check(until(lambda: status("registered")), "registered with the test server")
            check(not press("hold").get("ok"), "hold is refused without a call")

            # 1. Nothing is recorded unless asked.
            call()
            time.sleep(0.5)
            check(not status("recording") and hang_up() and last()["recording"] == "", "no recording by default")

            # 2. REC between calls: every call, in the chosen folder.
            check(not ask("recording_settings", folder=str(folder / "missing")).get("ok"), "a missing folder is refused")
            ask("recording_settings", folder=str(folder))
            press("rec")
            check(status("auto_record") and not status("recording"), "REC between calls means every call")
            call()
            check(until(lambda: status("recording"), 2), "the call is recorded from its answer")
            time.sleep(2.5)
            running = list(folder.glob("*.wav"))
            check(len(running) == 1 and len(read(str(running[0]))[1]) >= RATE,
                  "the file can be played while the call goes on")
            press("hold")
            check(until(lambda: peer.offers[-1] == "sendonly" and status("on_hold"), 3), "hold is offered to the other side")
            time.sleep(0.5)
            began = time.time()
            time.sleep(2.0)
            check(not [t for t, _ in peer.rtp_in if t > began], "no microphone sound is sent on hold")
            peer.pitch = AFTER
            press("hold")
            check(until(lambda: peer.offers[-1] == "sendrecv" and not status("on_hold"), 3), "the call goes on after the hold")
            time.sleep(2.0)
            check(bool([t for t, _ in peer.rtp_in if t > time.time() - 1]), "the microphone is sent again")
            press("rec")
            until(lambda: not status("recording"), 2)
            time.sleep(3.0)
            press("rec")
            check(until(lambda: status("recording"), 2), "REC in a call pauses and goes on")
            time.sleep(1.0)
            hang_up()
            entry = last()
            check(Path(entry["recording"]).parent == folder and len(list(folder.glob("*.wav"))) == 1
                  and not status("recording"), "one file per call, and the history knows it")
            left, right = read(entry["recording"])
            length, before, after = len(left) / RATE, tone_seconds(right, BEFORE), tone_seconds(right, AFTER)
            print(f"     file {length:.1f} s, call {entry['duration']} s, first tone {before} s, second {after} s, "
                  f"silence left {longest_silence(left):.1f} s, right {longest_silence(right):.1f} s")
            check(entry["duration"] - 4.5 <= length <= entry["duration"] - 1.5, "the pause is left out, the hold is not")
            check(before >= 2 and after >= 2.5, "the other side is on the right, before and after the hold")
            check(longest_silence(left) >= 2.2 and longest_silence(right) >= 2.2, "the hold is silence on both sides")

            # 3. The other side switches the sound off both ways: time is kept.
            peer.hold_answer = "inactive"
            call()
            time.sleep(1.0)
            press("hold")
            time.sleep(3.0)
            press("hold")
            time.sleep(1.0)
            hang_up()
            entry = last()
            length = len(read(entry["recording"])[0]) / RATE
            print(f"     file {length:.1f} s, call {entry['duration']} s")
            check(4.6 <= length <= 6.5, "a hold without any frames keeps its length")
            peer.hold_answer = "recvonly"

            # 4. Hold and resume faster than the other side answers.
            peer.delay = 1.0
            call()
            time.sleep(0.5)
            peer.offers.clear()
            press("hold")
            until(lambda: status("on_hold"), 2)
            press("hold")
            check(until(lambda: peer.offers == ["sendonly", "sendrecv"], 5) and not status("on_hold"),
                  "a quick resume still reaches the other side")
            print(f"     offers {peer.offers}, sent again {peer.repeats}")
            peer.delay = 0.0
            time.sleep(1.5)

            # 5. Closed by the other end of the line of a held call; the next call is not held.
            press("hold")
            until(lambda: status("on_hold"), 2)
            hang_up()
            call()
            check(not status("on_hold"), "a new call is not on hold")
            time.sleep(0.5)
            hang_up()

            # 6. The chosen folder is gone: the default one is used.
            for f in folder.glob("*.wav"):
                f.unlink()
            folder.rmdir()
            folder.write_text("")  # a file in its place: it cannot be made again
            call()
            check(until(lambda: status("recording"), 2), "recorded although the folder is gone")
            time.sleep(0.6)
            hang_up()
            check(Path(last()["recording"]).parent == Path(appdata) / "sosip" / "recordings",
                  "the default folder is used instead")

            # 7. An incoming call.
            peer.pitch = BEFORE
            peer.call()
            until(lambda: status("call_state") == "IncomingRinging")
            press("accept")
            check(until(lambda: status("recording"), 4), "an incoming call is recorded")
            time.sleep(1.5)
            hang_up()
            entry = last()
            check(entry["direction"] == "in" and tone_seconds(read(entry["recording"])[1], BEFORE) >= 1,
                  "its sound is in the file")

            # 8. A recording whose file is gone can be forgotten.
            check(not ask("history_action", action="play", index=len(ask("history")["entries"]) - 1).get("ok"),
                  "a call that was not recorded has nothing to play")
            Path(entry["recording"]).unlink()
            check(not ask("history_action", action="play", index=0).get("ok"), "a missing file is reported")
            ask("history_action", action="delete_recording", index=0)
            check(last()["recording"] == "" and last()["direction"] == "in", "it is forgotten, the call stays")
            press("rec")
            check(not status("auto_record"), "REC between calls switches it off")

            # 9. Exit in a recorded call: the history still gets it.
            press("rec")
            call()
            until(lambda: status("recording"), 2)
            time.sleep(1.0)
            byes = peer.byes
            exit_window(window.pid)
            window.wait(15)
            check(peer.byes == byes + 1, "exit in a call: the other side is told")
            entry = json.loads((control_file.parent / "history.json").read_text(encoding="utf-8"))["calls"]
            entry = max(entry, key=lambda c: c["time"])
            check(entry.get("recording") and len(read(entry["recording"])[1]) >= RATE // 2,
                  "exit in a call: its recording is in the history")
        except (OSError, ValueError, KeyError, IndexError, wave.Error, AssertionError, subprocess.TimeoutExpired) as e:
            check(False, f"the window stopped answering: {type(e).__name__}: {e}")
        finally:
            if window.poll() is None:
                window.terminate()
            window.wait()
            peer.sip.close()
            peer.rtp.close()
    print("FAILED: " + ", ".join(failures) if failures else "PASS: all recording and hold checks")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
