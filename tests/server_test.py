"""Exercise the actual IPv4 listener against an installed iperf3 and scripted peers."""

import json
import os
from pathlib import Path
import select
import socket
import struct
import subprocess
import sys
import time

HOST = "127.0.0.1"
COOKIE = b"a" * 36 + b"\x00"


def read(sock, length):
    buf = b""
    while len(buf) < length:
        chunk = sock.recv(length - len(buf))
        assert chunk, "unexpected EOF"
        buf += chunk
    return buf


def frame(payload):
    data = json.dumps(payload).encode()
    return struct.pack("!I", len(data)) + data


def line(server):
    assert select.select([server.stdout], [], [], 3)[0], "no server response"
    return server.stdout.readline().strip()


def check_recovery(addr, server):
    for payload in (struct.pack("!I", 9000), frame({"tcp": True, "parallel": 2, "time": 1}),
                    frame({"udp": True, "time": 1, "len": 4}), frame({"tcp": True, "time": 99999}),
                    frame({"a": [[[[[[0]]]]]]})):
        with socket.create_connection(addr, timeout=3) as c:
            c.sendall(COOKIE)
            assert read(c, 1) == b"\x09"
            c.sendall(payload)
            assert read(c, 1) == b"\x0b"

    with socket.create_connection(addr, timeout=3) as c:
        c.sendall(COOKIE[:5])  # truncated handshake
    with socket.create_connection(addr, timeout=3) as c:
        c.sendall(COOKIE)
        assert read(c, 1) == b"\x09"
        c.sendall(frame({"tcp": True, "time": 1}))
        assert read(c, 1) == b"\x0a"
        with socket.create_connection(addr, timeout=3) as bad:
            bad.sendall(b"b" * 36 + b"\0")
            assert read(bad, 1) == b"\xff"
        with socket.create_connection(addr, timeout=3) as stream:
            stream.sendall(COOKIE)
            assert read(c, 2) == b"\x01\x02"
            with socket.create_connection(addr, timeout=3) as busy:
                busy.sendall(COOKIE)
                assert read(busy, 1) == b"\xff"
            stream.sendall(b"test")
            c.sendall(b"\x0c")  # client abort, the next connection must work
            assert c.recv(1) == b""

    with socket.create_connection(addr, timeout=3) as c, socket.socket(type=socket.SOCK_DGRAM) as udp:
        udp.settimeout(3)
        c.sendall(COOKIE)
        assert read(c, 1) == b"\x09"
        for octet in frame({"udp": True, "time": 1, "len": 32, "udp_counters_64bit": 1}):
            c.sendall(bytes([octet]))
        assert read(c, 1) == b"\x0a"
        udp.connect(addr)
        udp.send(b"9876")
        assert udp.recv(4) == b"6789"
        assert read(c, 2) == b"\x01\x02"
        for seq in [1, 3, 2, 2, 5]:
            udp.send(struct.pack("!IIQ", 1, 0, seq) + b"x" * 16)
        time.sleep(0.05)
        c.sendall(b"\x04")
        assert read(c, 1) == b"\x0d"
        c.sendall(frame({"streams": [{"id": 1, "bytes": 160}]}))
        result = json.loads(read(c, struct.unpack("!I", read(c, 4))[0]))["streams"][0]
        assert result["errors"] == 1 and result["bytes"] == 128 and result["packets"] == 5
        assert read(c, 1) == b"\x0e"
        c.sendall(b"\x10")
        assert line(server) == "1 0 128 5 1 1"
    print("PASS malformed requests, busy, cookie, abort, fragmented JSON, loss, reorder and duplicates")


def main():
    with socket.socket() as s:
        s.bind((HOST, 0))
        addr = s.getsockname()
    client = os.getenv("IPERF3", "iperf3")
    server = subprocess.Popen([Path(sys.argv[1]).resolve(), str(addr[1])], stdout=subprocess.PIPE, text=True)
    try:
        assert line(server) == "ready"
        check_recovery(addr, server)
        for udp in (False, True):
            for reverse in (False, True):
                args = [client, "-c", HOST, "-p", str(addr[1]), "-t", "1", "-J"]
                if udp:
                    args.extend(["-u", "-b", "3M", "-l", "1400"])
                    if reverse:
                        args.append("--udp-counters-64bit")
                if reverse:
                    args.append("-R")
                proc = subprocess.run(args, capture_output=True, timeout=8, text=True)
                data = json.loads(proc.stdout)
                assert proc.returncode == 0 and "error" not in data, (data, proc.stderr)
                summary = data["end"]
                assert summary["sum_received"]["bytes"] > 0 and summary["sum_sent"]["bytes"] > 0
                u, rev, size, packets, lost, _ = map(int, line(server).split())
                assert (u, rev) == (udp, reverse) and size > 0
                if udp:
                    assert packets and 0 <= lost <= packets
                print("PASS", "UDP" if udp else "TCP", "reverse" if reverse else "forward")
        with socket.create_connection(addr, timeout=3) as control:
            control.sendall(COOKIE)
            assert read(control, 1) == b"\x09"
            server.terminate()
            assert server.wait(timeout=2) == 0
        print("PASS shutdown during parameter exchange")
    finally:
        if server.poll() is None:
            server.kill()
            server.wait()


if __name__ == "__main__":
    main()
