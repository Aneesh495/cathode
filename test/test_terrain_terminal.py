#!/usr/bin/env python3
"""Real terminal keyboard and HUD regression using the native app in a PTY."""
import errno
import fcntl
import os
import pty
import re
import select
import struct
import subprocess
import sys
import termios
import time


def exercise(binary):
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 112, 0, 0))
    original_flags = fcntl.fcntl(slave, fcntl.F_GETFL)
    child = subprocess.Popen([binary, "terrain", "--quality", "3000"],
                             stdin=slave, stdout=slave, stderr=slave,
                             close_fds=True)
    # Keep the original slave description to inspect its restored flags.
    # The native exit marker, not EOF, remains the success condition.

    def wait_for(pattern, limit=4):
        deadline = time.monotonic() + limit
        buf = b""
        while time.monotonic() < deadline:
            if select.select([master], [], [], 0.05)[0]:
                try:
                    chunk = os.read(master, 65536)
                except OSError as exc:
                    if exc.errno == errno.EIO:
                        break
                    raise
                if not chunk:
                    break
                buf = (buf + chunk)[-262144:]
                if re.search(pattern, buf):
                    return
            # The process can exit after writing its last bytes. Drain the
            # PTY to EOF/EIO rather than stopping on a process-status race.
        hud = re.findall(rb"scene:[^\x1b\r\n]{0,200}", buf)
        raise AssertionError(f"missing terminal state {pattern!r}; last HUD {hud[-2:]!r}; process status {child.poll()!r}")

    def key(data, pattern):
        os.write(master, data)
        wait_for(pattern)

    try:
        wait_for(rb"scene:terrain[^\x1b\r\n]*rows:serial")
        key(b"\r", rb"scene:terrain[^\x1b\r\n]*rows:banded")
        key(b"P", rb"scene:terrain[^\x1b\r\n]*rows:cached")
        key(b"P", rb"scene:terrain[^\x1b\r\n]*rows:table")
        key(b"P", rb"scene:terrain[^\x1b\r\n]*rows:banded")
        key(b"u", rb"scene:terrain[^\x1b\r\n]*alt:4\.0")
        key(b"d", rb"scene:terrain[^\x1b\r\n]*alt:3\.5")
        key(b"f", rb"scene:terrain[^\x1b\r\n]*rough:2\.0")
        key(b"?", rb"Terrain: Enter=.*P=")
        key(b"?", rb"scene:terrain[^\x1b\r\n]*rows:banded")
        key(b"\t", rb"scene:terrain[^\x1b\r\n]*CRT:broadcast")
        key(b"r", rb"scene:terrain[^\x1b\r\n]*rows:serial[^\x1b\r\n]*rough:1\.0")
        key(b"p", rb"scene:plasma")
        key(b"\x1b[C", rb"scene:terrain[^\x1b\r\n]*rows:serial")
        key(b"\x1b[A", rb"scene:plasma")
        key(b"n", rb"scene:terrain")
        os.write(master, b"q")
        wait_for(rb"cathode: clean exit", 4)
        if child.wait(timeout=2) != 0:
            raise AssertionError("native app did not exit successfully")
        final_flags = fcntl.fcntl(slave, fcntl.F_GETFL)
        if (final_flags ^ original_flags) & os.O_NONBLOCK:
            raise AssertionError(f"native app changed O_NONBLOCK: {original_flags:#x} -> {final_flags:#x}")
        print("terrain terminal controls: serial, banded, cached, table, altitude, roughness, help, CRT, navigation, reset")
    finally:
        if child.poll() is None:
            child.terminate()
            try:
                child.wait(timeout=2)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()
        os.close(slave)
        os.close(master)


if __name__ == "__main__":
    exercise(sys.argv[1])
