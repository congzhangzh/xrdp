# SPDX-License-Identifier: Apache-2.0
"""Exercise the KDE readiness helper without a desktop session.

Run as an unprivileged user in a disposable Linux namespace with a private
/tmp, Python 3 and /usr/bin/pipewire. Give the path to xrdp-kwin-ready as
the only argument. Each test uses fresh Unix sockets, a simulated Wayland
registry and, for the final round trip, its own PipeWire daemon.
"""
import os
from pathlib import Path
import select
import socket
import struct
import subprocess
import sys
import tempfile
from contextlib import contextmanager


def check(ok, label):
    if not ok:
        raise RuntimeError(label)


@contextmanager
def process(args, root):
    env = dict(PATH="/usr/bin:/bin", XDG_RUNTIME_DIR=str(root), HOME=str(root),
               PIPEWIRE_RUNTIME_DIR=str(root), LC_ALL="C")
    with subprocess.Popen(args, env=env, stdin=subprocess.DEVNULL,
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as child:
        try:
            yield child
        finally:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(2)
                except subprocess.TimeoutExpired:
                    child.kill()


def waiting(child):
    try:
        child.wait(0.15)
    except subprocess.TimeoutExpired:
        return
    raise RuntimeError("child exited early " + str(child.returncode))


def word(*args):
    return struct.pack("=" + "I" * len(args), *args)


def message(obj, op, data):
    return word(obj, ((8 + len(data)) << 16) | op) + data


def request(conn, opcode):
    data = bytearray()
    while len(data) < 12:
        part = conn.recv(12 - len(data))
        check(part, "short Wayland request")
        data.extend(part)
    obj, op, ident = struct.unpack("=3I", data)
    check((obj, op) == (1, (12 << 16) | opcode), "expected get_registry or sync")
    return ident


def done(cb):
    return message(cb, 0, word(1)) + message(1, 1, word(cb))


def output(reg, ident):
    return message(reg, 0, word(ident, 10) + b"wl_output\0\0\0" + word(4))


def remove(reg, ident):
    return message(reg, 1, word(ident))


def pipewire_abort(probe, root, client, reg, cb):
    # An output removed before sync must not trigger a connection.
    path = root / "pipewire-0"
    with socket.socket(socket.AF_UNIX) as early:
        early.bind(str(path))
        early.listen(1)
        client.sendall(output(reg, 7) + remove(reg, 7) + done(cb))
        check(not select.select([early], [], [], 0.3)[0], "used a withdrawn output")
        waiting(probe)
    path.unlink()
    with socket.socket(socket.AF_UNIX) as pw:
        pw.settimeout(4)
        pw.bind(str(path))
        client.sendall(output(reg, 9))
        waiting(probe)
        pw.listen(1)
        with pw.accept()[0]:
            waiting(probe)
        check(probe.wait(4) == 13, "PipeWire disconnect")


def final_check(probe, root, client, reg, mode):
    # The registry can change while waiting for PipeWire.
    waiting(probe)
    if mode == "wayland-lost":
        client.close()
    with process(["/usr/bin/pipewire"], root) as pw:
        if mode != "wayland-lost":
            cb = request(client, 0)
            waiting(probe)
            changes = b""
            if mode == "removed":
                changes = remove(reg, 9)
            elif mode == "multi":
                changes = output(reg, 10) + remove(reg, 9)
            elif mode == "other":
                changes = message(reg, 0, word(8, 8) + b"wl_seat\0" + word(1)) + remove(reg, 8)
            client.sendall(changes + done(cb))
        expected = 11 if mode in ("wayland-lost", "removed") else 0
        check(probe.wait(6) == expected and pw.poll() is None, "final Wayland round trip")
        if mode != "wayland-lost":
            check(client.recv(1) == b"", "Wayland socket still open")


def run(helper, mode):
    with tempfile.TemporaryDirectory(dir="/tmp") as tmp:
        root = Path(tmp)
        display = tmp + "/wayland-test"
        with process([helper, tmp, display], root) as probe, socket.socket(socket.AF_UNIX) as wl:
            waiting(probe)
            wl.settimeout(4)
            wl.bind(display)
            wl.listen(1)
            with wl.accept()[0] as client:
                client.settimeout(6)
                if mode == "eof":
                    client.close()
                    check(probe.wait(4) == 11, "Wayland disconnect")
                    return
                reg = request(client, 1)
                cb = request(client, 0)
                if mode == "pipewire-eof":
                    pipewire_abort(probe, root, client, reg, cb)
                    return
                client.sendall(done(cb))
                waiting(probe)
                client.sendall(output(reg, 9))
                final_check(probe, root, client, reg, mode)


if __name__ == "__main__":
    check(len(sys.argv) == 2 and os.getuid() != 0, "pass the helper path as a non-root user")
    for case in ("eof", "pipewire-eof", "sync", "removed", "multi", "other", "wayland-lost"):
        run(sys.argv[1], case)
        print("OK", case, flush=True)
