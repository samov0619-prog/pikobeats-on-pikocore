"""Set and verify volatile pikocore test parameters on Linux (Python 3.12+)."""

import argparse
import contextlib
import fcntl
import json
import os
from pathlib import Path
import select
import struct
import termios
import time
import tty


TRACK = ("sample", "pattern", "phase", "pitch", "level")
GLOBAL = ("bpm", "master")
LIMITS = ((0, 127), (0, 53), (0, 63), (2048, 8192), (0, 1000), (50, 305), (0, 1024))


def device(usb_path):
    ports = {}
    for entry in Path("/sys/class/tty").iterdir():
        if not entry.name.startswith("ttyACM"):
            continue
        for parent in entry.resolve().parents:
            if not (parent / "idVendor").is_file():
                continue
            if (
                (parent / "product").is_file()
                and (parent / "idVendor").read_text().strip() == "2e8a"
                and (parent / "idProduct").read_text().strip() in ("4001", "4009")
                and (parent / "product").read_text().strip() == "pikocore"
            ):
                ports[parent.name] = "/dev/" + entry.name
            break
    if usb_path is None and len(ports) == 1:
        return next(iter(ports.values()))
    if usb_path not in ports:
        raise ValueError(f"Select one pikocore with --usb-path. Available: {ports}")
    return ports[usb_path]


@contextlib.contextmanager
def serial_port(path):
    # TIOCEXCL excludes new opens, but doesn't evict a running Web Serial client.
    for process in Path("/proc").iterdir():
        if not process.name.isdecimal():
            continue
        try:
            for entry in (process / "fd").iterdir():
                if os.readlink(entry) == path:
                    raise ValueError(f"{path} busy; disconnect the loader first")
        except OSError:
            continue
    fd = os.open(path, os.O_RDWR | os.O_NONBLOCK | os.O_NOCTTY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        fcntl.ioctl(fd, termios.TIOCEXCL)
        params = termios.tcgetattr(fd)
        tty.cfmakeraw(params)
        params[4] = params[5] = termios.B115200
        termios.tcsetattr(fd, termios.TCSAFLUSH, params)
        fcntl.ioctl(fd, termios.TIOCMBIS, struct.pack("i", termios.TIOCM_DTR))
        try:
            yield fd
        finally:
            fcntl.ioctl(fd, termios.TIOCNXCL)
    finally:
        os.close(fd)


def exchange(fd, command):
    if os.write(fd, command) != len(command):
        raise OSError("Incomplete serial write")
    deadline = time.monotonic() + 2
    data = b""
    while b"\n" not in data and len(data) < 288:
        if not select.select([fd], [], [], max(0, deadline - time.monotonic()))[0]:
            raise TimeoutError("No reply; check USB and PIKO_USB_CONTROL=ON")
        chunk = os.read(fd, 288)
        if not chunk:
            raise OSError("USB disconnected")
        data += chunk
    if not data.endswith(b"\n") or data.count(b"\n") != 1 or len(data) > 288:
        raise ValueError("Invalid serial frame")
    return data[:-1]


def snapshot(line):
    parts = line.split()
    if len(parts) != 44 or parts[0] != b"CTRL1":
        raise ValueError(f"Expected CTRL1; got {line[:32]!r}")
    count, bpm, master, *values = map(int, parts[1:])
    tracks = [dict(zip(TRACK, values[i:i + 5])) for i in range(0, 40, 5)]
    return dict(samples=count, bpm=bpm, master=master, tracks=tracks)


def control(send, target, edits):
    if send(b"X") != b"SYNC":
        raise ValueError("CDC sync failed")
    state = snapshot(send(b"?"))
    if not edits:
        return state
    if edits.get("sample", -1) >= state["samples"]:
        raise ValueError(f"Sample outside bank ({state['samples']} samples)")
    fields = [target] + [edits.get(key, 0xffff) for key in TRACK + GLOBAL]
    request = "!" + "".join(f"{n:04x}" for n in fields) + "\n"
    ack = snapshot(send(request.encode("ascii")))
    actual = snapshot(send(b"?"))
    expected = {key: edits[key] for key in TRACK if key in edits}
    if "pattern" in edits:
        expected.setdefault("phase", 0)
    for result in (ack, actual):
        for key in GLOBAL:
            if key in edits and result[key] != edits[key]:
                raise ValueError(f"{key} mismatch")
        for index, track in enumerate(result["tracks"], 1):
            if target in (0, index) and not expected.items() <= track.items():
                raise ValueError(f"Track {index} mismatch")
    return actual


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--usb-path", help="physical USB path, e.g. 3-1")
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("show", help="read all eight tracks")
    edit = commands.add_parser("set", help="apply in RAM and read back")
    edit.add_argument("--track", choices=["all"] + list("12345678"))
    for key, (low, high) in zip(TRACK + GLOBAL, LIMITS):
        edit.add_argument("--" + key, type=int, help=f"{low}..{high}")
    args = parser.parse_args()
    edits = {}
    target = 0
    if args.action == "set":
        for key, (low, high) in zip(TRACK + GLOBAL, LIMITS):
            value = getattr(args, key)
            if value is not None:
                if not low <= value <= high:
                    parser.error(f"--{key} must be {low}..{high}")
                edits[key] = value
        if not edits or bool(args.track) != any(key in edits for key in TRACK):
            parser.error("Supply --track 1..8 or all for track parameters; omit it for globals alone")
        if args.track and args.track != "all":
            target = int(args.track)
    try:
        with serial_port(device(args.usb_path)) as fd:
            state = control(lambda cmd: exchange(fd, cmd), target, edits)
        print(json.dumps(state, indent=2))
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}. Check with show before retrying.\n")


if __name__ == "__main__":
    main()
