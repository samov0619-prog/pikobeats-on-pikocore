import socket
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from piko_control import control, exchange


client, server = socket.socketpair()
with client, server, subprocess.Popen([sys.argv[1], "--stdio"], stdin=server, stdout=server) as proc:
    server.close()
    sent = []

    def send(command):
        sent.append(command)
        return exchange(client.fileno(), command)

    try:
        start = control(send, 0, {})
        assert start["samples"] == 4 and len(start["tracks"]) == 8
        args = dict(sample=3, pattern=53, phase=63, pitch=8192, level=1000)
        state = control(send, 0, dict(args, master=0, bpm=305))
        assert state["tracks"] == [args] * 8 and state["master"] == 0 and state["bpm"] == 305
        state = control(send, 2, dict(pattern=15))
        assert state["tracks"][1] == dict(args, pattern=15, phase=0)
        assert state["tracks"][0] == state["tracks"][7] == args
        assert sent[-1] == b"?" and sent[-2].startswith(b"!")
        sent.clear()
        try:
            control(send, 1, dict(sample=4))
            raise AssertionError("invalid sample was accepted")
        except ValueError:
            assert sent == [b"X", b"?"]
        sent.clear()

        def unsupported(command):
            sent.append(command)
            return b"SYNC" if command == b"X" else b"ERR"

        try:
            control(unsupported, 1, dict(level=1))
            raise AssertionError("unsupported firmware accepted")
        except ValueError:
            assert sent == [b"X", b"?"]
    finally:
        client.close()
    assert proc.wait(timeout=2) == 0
