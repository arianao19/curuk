"""Exercise the settings form through its normal terminal entry point."""
import fcntl
import os
import pty
import select
import signal
import struct
import subprocess
import tempfile
import termios
import time
from pathlib import Path


def resize(fd, rows, columns):
    time.sleep(0.05)  # curses misses a resize that lands between redraw and read
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))


def expect(fd, text):
    output = b""
    deadline = time.monotonic() + 5
    while text not in output:
        remaining = deadline - time.monotonic()
        assert remaining > 0 and select.select([fd], [], [], remaining)[0], (text, output)
        output += os.read(fd, 65536)
    return output


def settle(fd):
    while select.select([fd], [], [], 0.2)[0]:
        os.read(fd, 65536)


def exercise(config, save):
    terminal, child = pty.openpty()
    resize(child, 24, 80)
    env = dict(os.environ, TERM="xterm", XDG_RUNTIME_DIR=str(config.parent))
    process = subprocess.Popen(["./curuk", "-c", config, "settings", "--tui"],
                               stdin=child, stdout=child, stderr=child, env=env)
    try:
        opening = expect(terminal, b"?: help")
        for label in (b"Keyboard & pointer", b"Grid shortcut", b"Desktop", b"Shortcut that opens"):
            assert label in opening, (label, opening)
        assert b"Unsaved changes" not in opening
        os.write(terminal, b"\t\r")
        expect(terminal, b"Enter: done")
        os.write(terminal, b"\x7f")
        expect(terminal, b"Unsaved changes")
        os.write(terminal, b"1")
        expect(terminal, b"1")
        os.write(terminal, b"\x03")
        expect(terminal, b"Discard changes?")
        os.write(terminal, b"n")
        expect(terminal, b"Enter: done")  # back in the field, text kept
        os.write(terminal, b"\x1bb\x1bb")  # Alt+B is not Esc
        resize(child, 4, 12)
        process.send_signal(signal.SIGWINCH)
        expect(terminal, b"Resize")
        resize(child, 8, 32)
        process.send_signal(signal.SIGWINCH)
        expect(terminal, b"Scroll step")
        os.write(terminal, b"7\r\t\t\t\r\rExample\r")
        settle(terminal)
        os.write(terminal, b"\x1b")
        settle(terminal)  # a key in the same burst would make it an Alt chord
        if save:
            os.write(terminal, b"\t\r")
        else:
            os.write(terminal, b"\t\t\r")
            expect(terminal, b"Discard changes?")
            os.write(terminal, b"y")
        expect(terminal, b"\x1b[?1049l")
        assert process.wait(timeout=5) == 0
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        os.close(child)
        os.close(terminal)


with tempfile.TemporaryDirectory() as directory:
    config = Path(directory) / "curuk.toml"
    config.write_text("# keep this comment\n")
    exercise(config, False)
    assert config.read_text() == "# keep this comment\n"
    exercise(config, True)
    saved = config.read_text()
    assert "# keep this comment" in saved and "scroll_step = 17" in saved, saved
    assert 'excluded_apps = ["Example"]' in saved, saved
    print("Settings TUI save, discard, and live resize passed.")
