#!/usr/bin/env python3
"""Security checks against a running window, on loopback addresses only.

Usage: python window_security.py [path of sosip.exe]   (default: build/sosip.exe)

Starts the window with a throwaway profile (its own APPDATA), so the real
accounts are never touched, and plays the other side of SIP itself:
  - a server that is not the account's own asks for a password;
  - a stranger calls while auto answer is on, then the account's server does;
  - the account's server is changed without typing the password again;
  - the in-app MCP server gets malformed UTF-8 and a silent client.
No sound is sent; the window rings for a moment. It runs beside an open
sosip. Exit code 0 when every check passes.
"""
import http.client
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SERVER, STRANGER = "127.0.0.1", "127.0.0.2"
SIP_PORT = 5071
MCP_PORT = 18765
SDP = ("v=0\r\no=t 1 1 IN IP4 {ip}\r\ns=-\r\nc=IN IP4 {ip}\r\nt=0 0\r\nm=audio 40000 RTP/AVP 8\r\n"
       "a=rtpmap:8 PCMA/8000\r\na=sendrecv\r\n")


class Peer:
    """One SIP side on ip:SIP_PORT over UDP."""

    def __init__(self, ip: str, challenge: bool):
        self.ip, self.challenge = ip, challenge
        self.contact, self.addr = "", None
        self.authorized: list[str] = []  # Authorization headers received
        self.challenged = 0
        self.byes = 0
        self.answers: list[int] = []     # final statuses to our INVITEs
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind((ip, SIP_PORT))
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self):
        while True:
            try:
                data, addr = self.sock.recvfrom(65535)
            except ConnectionResetError:
                continue
            except OSError:
                return
            lines = data.decode("latin1").split("\r\n\r\n")[0].split("\r\n")
            get = lambda n: [x for x in lines[1:] if x.lower().startswith(n + ":")]
            first = lines[0].split(" ")
            if first[0] == "SIP/2.0":
                status = int(first[1])
                if status >= 200 and "INVITE" in get("cseq")[0]:
                    self.answers.append(status)
                    self._send("ACK", get("to")[0], get("from")[0], get("call-id")[0], addr)
                continue
            method = first[0]
            if method in ("ACK", ""):
                continue
            self.authorized += get("authorization") + get("proxy-authorization")
            extra, status, body = [], "200 OK", ""
            if method == "REGISTER":
                self.contact = get("contact")[0].split("<")[1].split(">")[0]
                self.addr = addr
                extra = [*get("contact"), "Expires: 600"]
            elif method == "INVITE" and self.challenge:
                self.challenged += 1
                status = "407 Proxy Authentication Required"
                extra = ['Proxy-Authenticate: Digest realm="r", nonce="abc", algorithm=MD5']
            elif method == "INVITE":
                body = SDP.format(ip=self.ip)
                extra = [f"Contact: <sip:x@{self.ip}:{SIP_PORT}>", "Content-Type: application/sdp"]
            elif method == "BYE":
                self.byes += 1
            to = get("to")[0]
            to = to if ";tag=" in to else to + ";tag=peer"
            self._write([f"SIP/2.0 {status}", *get("via"), *get("from"), to, *get("call-id"), *get("cseq"),
                         *extra], body, addr)

    def _write(self, head: list[str], body: str, addr):
        head = [*head, f"Content-Length: {len(body)}"]
        self.sock.sendto(("\r\n".join(head) + "\r\n\r\n" + body).encode(), addr)

    def _send(self, method, to, sender, call_id, addr, body="", cseq=1):
        self._write([f"{method} {self.target} SIP/2.0",
                     f"Via: SIP/2.0/UDP {self.ip}:{SIP_PORT};branch=z9hG4bK{call_id[-6:]}{method}{cseq}",
                     sender, to, call_id, f"CSeq: {cseq} {method}", "Max-Forwards: 70",
                     f"Contact: <sip:x@{self.ip}:{SIP_PORT}>",
                     *(["Content-Type: application/sdp"] if body else [])], body, addr)

    def call(self, uri: str, addr, call_id: str):
        self.target = uri
        self._send("INVITE", f"To: <{uri}>", f'From: "Eve" <sip:eve@{self.ip}>;tag={call_id}',
                   f"Call-ID: {call_id}", addr, SDP.format(ip=self.ip))

    def cancel(self, uri: str, addr, call_id: str):
        # CANCEL shares the branch of its INVITE.
        self._write([f"CANCEL {uri} SIP/2.0",
                     f"Via: SIP/2.0/UDP {self.ip}:{SIP_PORT};branch=z9hG4bK{('Call-ID: ' + call_id)[-6:]}INVITE1",
                     f'From: "Eve" <sip:eve@{self.ip}>;tag={call_id}', f"To: <{uri}>", f"Call-ID: {call_id}",
                     "CSeq: 1 CANCEL", "Max-Forwards: 70"], "", addr)


def main() -> int:
    exe = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "build" / "sosip.exe").resolve()
    failures = []

    def check(ok, name):
        print(("PASS " if ok else "FAIL ") + name, flush=True)
        if not ok:
            failures.append(name)

    with tempfile.TemporaryDirectory(prefix="sosip-sec-", ignore_cleanup_errors=True) as appdata:
        server, stranger = Peer(SERVER, False), Peer(STRANGER, True)
        # Its output names the audio devices and addresses of this machine.
        window = subprocess.Popen([str(exe)], env={**os.environ, "APPDATA": appdata,
                                       "SOSIP_INSTANCE": f"test{os.getpid()}"},
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        control_file = Path(appdata) / "sosip" / "control.json"

        def ask(command, **args):
            c = json.loads(control_file.read_text())
            conn = http.client.HTTPConnection("127.0.0.1", c["port"], timeout=15)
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
                time.sleep(0.1)
            return False

        def mcp(body: bytes):
            conn = http.client.HTTPConnection("127.0.0.1", MCP_PORT, timeout=10)
            conn.request("POST", "/mcp", body, {"Content-Type": "application/json"})
            return conn.getresponse().read()

        state = lambda: ask("status")["call_state"]
        try:
            if not until(lambda: ask("status").get("engine_running")):
                print("FAIL the window did not start (is another sosip open?)")
                return 1
            ask("account_action", action="new")
            ask("account_card", login="alice", server=SERVER, port=str(SIP_PORT), transport="udp",
                password="test-password", submit=True)
            check(until(lambda: ask("status")["registered"]), "registered with the test server")

            # 1. The password is not used against another host.
            ask("set_number", number=f"sip:eve@{STRANGER}:{SIP_PORT}")
            ask("press", action="call")
            until(lambda: stranger.challenged and state() in ("Idle", "Failed"))
            time.sleep(0.5)
            user_digests = [h for h in stranger.authorized if _digest_matches(h, "test-password")]
            check(stranger.challenged > 0 and not user_digests,
                  "a foreign host asking for a password gets nothing made from it")

            # A direct call that needs no password still works.
            stranger.challenge = False
            ask("set_number", number=f"sip:eve@{STRANGER}:{SIP_PORT}")
            ask("press", action="call")
            connected = until(lambda: state() == "Connected")
            ask("press", action="hangup")
            check(connected and until(lambda: state() == "Idle" and stranger.byes == 1),
                  "a direct call to another host connects and hangs up")

            # 2. Auto answer takes calls from the account's server only.
            ask("press", action="aa")
            stranger.call(server.contact, server.addr, "stranger-1")
            until(lambda: state() == "IncomingRinging", 4)
            time.sleep(1.6)
            check(state() == "IncomingRinging" and 200 not in stranger.answers,
                  "auto answer leaves a stranger's call ringing")
            stranger.cancel(server.contact, server.addr, "stranger-1")
            until(lambda: state() in ("Idle", "Failed"), 4)
            server.call(server.contact, server.addr, "server-1")
            check(until(lambda: state() == "Connected", 5), "auto answer takes the server's call")
            ask("press", action="hangup")
            until(lambda: state() in ("Idle", "Failed"), 4)
            ask("press", action="aa")

            # 3. The server cannot be changed without the password.
            ask("account_action", action="edit", index=0)
            moved = ask("account_card", server=STRANGER, submit=True)
            ask("account_card", cancel=True)
            check(not moved.get("ok") and ask("accounts")["entries"][0]["server"] == SERVER,
                  "another server needs the password again")

            # 4. The in-app MCP server.
            ask("mcp_settings", enabled=True, port=MCP_PORT)
            up = lambda: ask("status")["mcp"]["running"]
            check(until(up), "the MCP server runs")
            try:
                mcp(b'{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"app_screenshot",'
                    b'"arguments":{"path":"' + Path(appdata).as_posix().encode() + b'/missing/\xff.png"}}}')
            except (OSError, http.client.HTTPException):
                pass
            time.sleep(0.5)
            check(window.poll() is None, "malformed UTF-8 does not end the program")
            if window.poll() is None:
                silent = socket.create_connection(("127.0.0.1", MCP_PORT))
                time.sleep(0.4)
                begin = time.time()
                ask("mcp_settings", enabled=False)
                check(until(lambda: not up(), 4) and time.time() - begin < 3,
                      "a silent client does not put off switching it off")
                silent.close()
        except (OSError, ValueError, KeyError) as e:
            check(False, f"the window stopped answering: {type(e).__name__}: {e}")
        finally:
            if window.poll() is None:
                window.terminate()
            window.wait()
            server.sock.close()
            stranger.sock.close()
    print("FAILED: " + ", ".join(failures) if failures else "PASS: all window security checks")
    return 1 if failures else 0


def _digest_matches(header: str, password: str) -> bool:
    """True when the digest response in the header was made from password."""
    import hashlib
    import re
    f = dict(re.findall(r'(\w+)="?([^",]+)"?', header))
    md5 = lambda s: hashlib.md5(s.encode()).hexdigest()
    ha1 = md5(f"{f.get('username')}:{f.get('realm')}:{password}")
    return f.get("response") == md5(f"{ha1}:{f.get('nonce')}:{md5('INVITE:' + f.get('uri', ''))}")


if __name__ == "__main__":
    raise SystemExit(main())
