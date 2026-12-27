# SPDX-License-Identifier: Apache-2.0
"""Exercise the KDE listener notification without connecting to chansrv.

Run as a non-root user in a disposable Linux namespace with an empty
private /run, its own /tmp/home and read-only /usr and /etc. Pass the
path to xrdp-chansrv as the only argument. Discard the namespace and
temporary sockets when the test ends.
"""
import os
from pathlib import Path
import select
import subprocess
import sys
from contextlib import ExitStack


def check(ok):
    if not ok:
        raise ValueError


def run(exe, case, directory):
    env = dict(PATH="/usr/bin:/bin", HOME="/tmp/home", XDG_RUNTIME_DIR="/tmp/home",
               WAYLAND_DISPLAY="kde-12345", LC_ALL="C")
    if case == "no-api":
        env["WAYLAND_DISPLAY"] = "kde-12346"
        (directory / "xrdpapi_kde-12346").mkdir()
    with ExitStack() as stack:
        read, write = os.pipe2(os.O_CLOEXEC | (0 if case == "blocking" else os.O_NONBLOCK))
        if case == "closed":
            os.close(read)
        else:
            stack.callback(os.close, read)
        try:
            fd = read if case == "reader" else write
            if case == "nonpipe":
                fd = os.open("/dev/null", os.O_WRONLY | os.O_NONBLOCK | os.O_CLOEXEC)
                stack.callback(os.close, fd)
            if case == "display":
                env["WAYLAND_DISPLAY"] = "gnome-12345"
            args = {"missing": [], "extra": [str(fd), "x"], "suffix": [f"{fd}x"],
                    "standard": ["2"], "overflow": ["9" * 30]}.get(case, [str(fd)])
            child = stack.enter_context(subprocess.Popen(
                [exe, "--ready-fd", *args], env=env, pass_fds=(fd,),
                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        finally:
            os.close(write)
        try:
            if case == "closed":
                # sesexec went away before the notification could be written.
                check(child.wait(3) == 0)
                return
            if case in ("channels", "no-api"):
                check(select.select([read], [], [], 6)[0] and os.read(read, 16) == b"R")
                display = env["WAYLAND_DISPLAY"]
                check((directory / ("xrdp_chansrv_socket_" + display)).is_socket())
                api = directory / ("xrdpapi_" + display)
                check(api.is_socket() if case == "channels" else api.is_dir())
            else:
                check(child.wait(3) == 1)
            check(select.select([read], [], [], 2)[0] and os.read(read, 16) == b"")
            if case in ("channels", "no-api"):
                check(child.poll() is None)
            else:
                check(not any(directory.iterdir()))
        finally:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(3)
                except subprocess.TimeoutExpired:
                    child.kill()


def main():
    check(sys.platform == "linux" and os.getuid() != 0 and len(sys.argv) == 2)
    check(Path("/tmp/home").is_dir() and not any(Path("/run").iterdir()))
    directory = Path("/run/xrdp") / str(os.getuid())
    directory.mkdir(mode=0o700, parents=True)
    for case in ("blocking", "reader", "nonpipe", "display", "missing", "extra",
                 "suffix", "standard", "overflow"):
        run(sys.argv[1], case, directory)
    print("OK rejected", flush=True)
    run(sys.argv[1], "closed", directory)
    run(sys.argv[1], "channels", directory)
    run(sys.argv[1], "no-api", directory)
    print("OK channels", flush=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError):
        sys.exit("chansrv readiness test failed")
