"""Terminal-only cases for run.sh. Run each case in its own directory."""

import errno
import os
import pty
import select
import shlex
import signal
import sys
import termios
import time
from pathlib import Path


WAITING = "hot reload: waiting for a reload request"
LOOP = '''def run():
    print "ready"
    flush_output()
    while true:
        if hot_reload(): return
run()
'''


def wait_for(check, description, terminal):
    end = time.monotonic() + 5
    while not check():
        if time.monotonic() >= end:
            raise SystemExit(f"timed out waiting for {description}")
        # Drain terminal echo so that a shell write never blocks on a full PTY buffer.
        if select.select([terminal], [], [], 0.02)[0]:
            try:
                if os.read(terminal, 4096):
                    continue
            except OSError as error:
                if error.errno != errno.EIO:
                    raise
            time.sleep(0.02)


def wait_for_prompt(terminal):
    # Readline makes a single keystroke readable, even without a newline.
    wait_for(lambda: not termios.tcgetattr(terminal)[3] & termios.ICANON,
             "the shell to read at its prompt", terminal)


def main(binary, case):
    source = Path("main.lobster")
    out, err = Path("out"), Path("out.err")
    out.touch()
    err.touch()
    background = case in ("tty-key", "tty-signal")
    live = background or case == "tty-foreground"
    source.write_text(LOOP if live else
                      "var broken =\n" if case == "tty-compile" else "assert false\n")

    pid, terminal = pty.fork()
    if pid == 0:
        if background:
            os.environ.update(INPUTRC="/dev/null", PS1="", PROMPT_COMMAND="")
            os.execvp("bash", ["bash", "--norc", "--noprofile", "-i"])
        with out.open("wb") as stdout, err.open("wb") as stderr:
            os.dup2(stdout.fileno(), 1)
            os.dup2(stderr.fileno(), 2)
        os.execv(binary, [binary, "--hot-reload", str(source)])

    job = None
    try:
        if background:
            wait_for_prompt(terminal)
            job_file = Path("out.job")
            os.write(terminal, f"{shlex.quote(binary)} --hot-reload main.lobster "
                     ">out 2>out.err & P=$!; echo $P >out.job\n".encode())
            wait_for(lambda: job_file.exists() and job_file.stat().st_size,
                     "the background job PID", terminal)
            job = int(job_file.read_text())
        if live:
            wait_for(lambda: out.read_text() == "ready\n", "ready", terminal)
        else:
            wait_for(lambda: WAITING in err.read_text(), WAITING, terminal)
            diagnostic = ("hot reload compile error:" if case == "tty-compile"
                          else "assertion failed: false")
            assert diagnostic in err.read_text()
            assert termios.tcgetattr(terminal)[3] & termios.ICANON
            os.write(terminal, b"\x04")  # Ctrl-D at the start of an empty line.
            time.sleep(0.25)  # Let the waiting loop read the EOF before the command.

        source.write_text('def run(): print "fixed"\nrun()\n' if live else 'print "fixed"\n')
        if background:
            wait_for_prompt(terminal)
            os.write(terminal, b"x" if case == "tty-key" else b"k")
            time.sleep(0.25)  # Keep the first keystroke separate from the signal command.
            if case == "tty-key":
                os.kill(job, signal.SIGUSR1)
            else:
                os.write(terminal, b"ill -USR1 $P\n")
        else:
            if case == "tty-restart":
                os.write(terminal, b":restart\n")
                wait_for(lambda: err.read_text().count(WAITING) == 2,
                         "a second wait after :restart", terminal)
            os.write(terminal, b":reload\n")

        expected = "ready\nfixed\n" if live else "fixed\n"
        wait_for(lambda: out.read_text() == expected, "fixed program output", terminal)
        if live:
            assert err.read_text().count("hot reload: reloaded") == 1
        if background:
            os.write(terminal, b'\x15wait "$P"; exit $?\n')  # Clear a partial shell command.

        def exited():
            nonlocal pid, job
            child, status = os.waitpid(pid, os.WNOHANG)
            if not child:
                return False
            pid = job = None
            assert status == 0, f"exit status {status}"
            return True

        wait_for(exited, "exit with status 0", terminal)
    finally:
        if job is not None:
            try:
                os.kill(job, signal.SIGKILL)
            except ProcessLookupError:
                pass
        os.close(terminal)
        if pid is not None:
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            os.waitpid(pid, 0)


if __name__ == "__main__":
    main(*sys.argv[1:])
