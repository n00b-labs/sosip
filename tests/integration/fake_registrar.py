#!/usr/bin/env python3
"""Fake SIP registrar on 127.0.0.1 only, for sosip --register tests.

Usage: python fake_registrar.py <401|403|200> <port>
Replies to every REGISTER with the configured status. Logs nothing
sensitive (no headers containing credentials are printed).
"""
import socket
import sys

MODES = ("401", "403", "200")


def header(headers, name):
    for line in headers:
        if line.lower().startswith(name.lower() + ":"):
            return line.split(":", 1)[1].strip()
    return ""


def build_response(request, mode):
    head, _, _ = request.partition("\r\n\r\n")
    lines = head.split("\r\n")
    headers = lines[1:]
    via = header(headers, "Via")
    from_ = header(headers, "From")
    to = header(headers, "To")
    call_id = header(headers, "Call-ID")
    cseq = header(headers, "CSeq")
    contact = header(headers, "Contact")
    if mode == "401":
        status = "401 Unauthorized"
        extra = ('WWW-Authenticate: Digest realm="sosip-test", '
                 'nonce="12345678", algorithm=MD5, qop="auth"\r\n')
    elif mode == "403":
        status = "403 Forbidden"
        extra = ""
    else:
        status = "200 OK"
        if not contact or contact == "*":
            contact = "<sip:alice@127.0.0.1:5060>"
        extra = f"Contact: {contact}\r\nExpires: 3600\r\n"
    resp = (
        f"SIP/2.0 {status}\r\n"
        f"Via: {via}\r\n"
        f"From: {from_}\r\n"
        f"To: {to};tag=fakereg\r\n"
        f"Call-ID: {call_id}\r\n"
        f"CSeq: {cseq}\r\n"
        f"Content-Length: 0\r\n"
        + extra
        + "\r\n"
    )
    return resp.encode("utf-8")


def main(argv):
    if len(argv) != 3 or argv[1] not in MODES:
        print(f"usage: {argv[0]} <{'|'.join(MODES)}> <port>", file=sys.stderr)
        return 2
    mode, port = argv[1], int(argv[2])
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("127.0.0.1", port))  # 127.0.0.1 only, never 0.0.0.0
    sock.settimeout(1.0)
    print(f"fake registrar mode={mode} listening on 127.0.0.1:{port}", flush=True)
    while True:
        try:
            data, addr = sock.recvfrom(65535)
        except socket.timeout:
            continue
        except KeyboardInterrupt:
            return 0
        if not data.startswith(b"REGISTER"):
            continue
        sock.sendto(build_response(data.decode("utf-8", "replace"), mode), addr)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
