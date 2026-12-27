"""Ctrl+C stops a statement, and the program ends with an error message and not at once. In a terminal
the shell goes on, but these tests have none. The unit tests look at every place where a query can stop.
"""

import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from engine import binary

# Many minutes of work, but for a join that needs little memory.
LONG = "select count(*) from t a, t b, t c, t d where a.x + b.x + c.x + d.x < 0"
ROWS = " union all ".join(f"select {number} as x" for number in range(500))


def interrupt(options: list[str]) -> tuple[int, str, str]:
    """Runs statements and presses Ctrl+C while the long one runs."""
    program = subprocess.Popen(
        [binary(), "--format", "csv", *options],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        encoding="utf-8",
    )
    try:
        program.stdin.write(f"create table t as {ROWS};\nselect 'ready' as word;\n")
        # The shell saves after a line, so the new table is not in the file when the long one begins.
        program.stdin.write(f"create table u as select x from t; {LONG};\n")
        program.stdin.flush()
        while program.stdout.readline() != "ready\n":
            assert program.poll() is None
        time.sleep(0.5)
        if sys.platform == "win32":
            import ctypes

            # For all programs of this console, which nobody else has.
            ctypes.windll.kernel32.GenerateConsoleCtrlEvent(0, 0)
        else:
            program.send_signal(signal.SIGINT)
        output, errors = program.communicate(timeout=20)
    finally:
        program.kill()
    return program.returncode, output, errors


def main(options: list[str]) -> None:
    if sys.platform == "win32":
        import ctypes

        # A handler of its own, because a program that ignores Ctrl+C passes that on to its children.
        signal.signal(signal.SIGINT, lambda *_: None)
        ctypes.windll.kernel32.SetConsoleCtrlHandler(None, False)
    with tempfile.TemporaryDirectory() as folder:
        file = str(Path(folder) / "a.qry")
        code, output, errors = interrupt([*options, file])
        assert "the query was cancelled" in errors, errors
        assert "save" not in errors, errors
        assert output == "table u created with 500 rows\n", output
        assert code == 1
        # The same Ctrl+C does not stop the save of the statements that have worked.
        rows = subprocess.run(
            [binary(), "--format", "csv", file, "-c", "select count(*) as rows from u"],
            capture_output=True,
            encoding="utf-8",
            check=True,
        )
        assert rows.stdout == "rows\n500\n", rows


def test_interrupt():
    # On Windows Ctrl+C reaches every program of a console, so this one gets its own, without a window.
    flags = subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0
    for options in (["--threads", "1"], ["--threads", "4"], ["--memory", "1MB"]):
        subprocess.run([sys.executable, __file__, *options], check=True, creationflags=flags, timeout=60)


if __name__ == "__main__":
    main(sys.argv[1:])
