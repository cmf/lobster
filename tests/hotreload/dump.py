"""Test error dumps, native dumps, and (with an engine binary) manual dumps."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time


def run(command, cwd, status):
    with subprocess.Popen(command, cwd=cwd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True) as process:
        # Keep stdin open and empty. A debugger must not wait for it without a session.
        try:
            actual = process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
            raise
        output = process.stdout.read()
    assert actual == status, (command, actual, output)
    return output


def read_dump(directory, output):
    dumps = list(directory.glob("crash_stack_trace_memory_dump_*.flex"))
    assert len(dumps) == 1, (dumps, output)
    return decode_dump(dumps[0])


def written_dump_path(output):
    match = re.search(r"^(.+\.flex) written succesfully$", output, re.MULTILINE)
    assert match, output
    return Path(match[1]).resolve()


def decode_dump(path):
    return json.loads(run([args.lobster, reader, "--", path.name], path.parent, 0))


def test_error(command, directory, level, use_records=True):
    output = run(command, directory, 1)
    assert "assertion failed: live > 100" in output, output
    dumps = list(directory.glob("crash_stack_trace_memory_dump_*.flex"))
    if not level.endswith("-dump"):
        assert not dumps, dumps
        return output

    dump = read_dump(directory, output)
    assert "assertion failed: live > 100" in dump[0], dump
    frames = {name: locals_ for name, locals_ in dump[1:]}
    assert "expired =" not in output, output
    assert all("expired" not in locals_ for locals_ in frames.values()), dump
    assert "in function " in output, output
    if use_records:
        frame, = [locals_ for name, locals_ in frames.items() if ".run[" in name]
        assert frame == {"a": "<borrowed>", "h": "<borrowed>", "one": "<borrowed>",
                         "live": 41}, dump
        for name, value in frame.items():
            assert f"        {name} = {value}\n" in output, output
    else:
        # The old frame table has no visibility or borrow records.
        assert all(not locals_ for locals_ in frames.values()), dump
        assert "        " not in output, output
    return output


# The frame locations after a call returned in the statement, and a local that is not yet set.
LINE_CASES = {
    "dump_loop": (["main.lobster:2"], "later"),
    "dump_second": (["main.lobster:1", "main.lobster:3", "main.lobster:8"], "future"),
    "dump_nonlocal": (["main.lobster:6"], None),
    "dump_function_value": (["main.lobster:3", "main.lobster:6"], "later"),
    "dump_split": (["std.lobster:183", "main.lobster:2"], None),
    "dump_static": (["main.lobster:2"], None),
    "dump_implicit_loop": (["main.lobster:4", "main.lobster:9"], "n"),
    "dump_explicit_loop": (["main.lobster:4", "main.lobster:9"], "n"),
    "dump_cond_static": (["main.lobster:1"], "cond"),
}
LOOP_LOCALS = {"dump_implicit_loop": {"seed": 3}, "dump_explicit_loop": {"seed": 3, "i": 1}}


def test_lines(case, command, fixture):
    locations, forbidden = LINE_CASES[fixture]
    output = run(command, case, 1)
    dump = read_dump(case, output)
    assert f"VM error ({locations[0]}):" in output, output
    assert [name.rsplit("[", 1)[1] for name, _ in dump[1:]] == [f"{l}]" for l in locations], dump
    if forbidden:
        assert all(forbidden not in locals_ for _, locals_ in dump[1:]), dump
        assert f"        {forbidden} = " not in output, output
    if fixture in LOOP_LOCALS:
        assert dump[1][1] == LOOP_LOCALS[fixture], dump
        for name, value in LOOP_LOCALS[fixture].items():
            assert f"        {name} = {value}\n" in output, output


def test_loop_session(case, fixture):
    command = [args.lobster, "--hot-reload", "--runtime-debugger-dump", "main.lobster"]
    with subprocess.Popen(command, cwd=case, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True) as process:
        output = process.communicate(":bt\n:locals\n:p n\n:set n = 77\n:quit\n", timeout=10)[0]
    assert process.returncode == 1, output
    assert "#0 run main.lobster:4\n" in output, output
    assert "\nn = " not in output, output
    assert output.count("debug error: local n is not available here") == 2, output
    for name, value in LOOP_LOCALS[fixture].items():
        assert f"\n{name} = {value}\n" in output, output
    dump = read_dump(case, output)
    assert dump[1] == ["int.run[main.lobster:4]", LOOP_LOCALS[fixture]], dump


def test_inline(case, forbidden, call_line, level, backend):
    output = run([args.lobster, *backend, f"--runtime-{level}", "main.lobster"], case, 1)
    dump = read_dump(case, output)
    assert "assertion failed: live" in dump[0], dump
    assert all(forbidden not in locals_ for _, locals_ in dump[1:]), dump
    assert f"        {forbidden} = " not in output, output
    helper, caller = dump[1:3]
    assert ".check[" in helper[0] and "live" in helper[1], dump
    assert caller[0].endswith(f"[main.lobster:{call_line}]"), dump


def wait_log(process, log, marker, start=0):
    deadline = time.monotonic() + 10
    while True:
        output = log.read_text()
        if marker in output[start:]:
            return output
        assert process.poll() is None and time.monotonic() < deadline, output
        time.sleep(0.01)


def test_session(case, function, indexes, action):
    log = case / "session.log"
    with log.open("w") as output_file, subprocess.Popen(
        [args.lobster, "--hot-reload", "--runtime-debugger-dump", "main.lobster"],
        cwd=case, stdin=subprocess.PIPE, stdout=output_file, stderr=subprocess.STDOUT,
        text=True,
    ) as process:
        try:
            output = wait_log(process, log, "debug: stopped at ")
            assert list(case.glob("crash_stack_trace_memory_dump_*.flex")), output
            for i in indexes:
                process.stdin.write(f":frame {i}\n:locals\n")
            process.stdin.write(f"{action}\n")
            process.stdin.flush()
            if action == ":c":
                wait_log(process, log, "hot reload: waiting for a reload request")
                process.terminate()
            else:
                assert process.wait(timeout=10) == 1, log.read_text()
        finally:
            if process.poll() is None:
                process.kill()
    output = log.read_text()
    dump = read_dump(case, output)
    assert output.count("is shadowed in a newer frame") == len(indexes) - 1, output
    frames = [dump[i + 1] for i in indexes]
    assert all(f".{function}[" in name for name, _ in frames), dump
    assert frames[0][1] and all(not locals_ for _, locals_ in frames[1:]), dump
    if action == ":c":
        trace = output.split(f"in function int.{function}[")
        assert len(trace) == len(indexes) + 1, output
        for frame in trace[2:]:
            assert "        " not in frame.split("in function ", 1)[0], output


def test_restart(case, action):
    source = case / "main.lobster"
    source.write_text("def fail(n:int):\n    assert n > 100\nfail(11)\n")
    log = case / "session.log"
    stop = "debug: stopped at main.lobster:2 in fail (error: assertion failed: n > 100)\n(debug)\n"
    # Start early in a second so both errors can use the same timestamp. Retry only if
    # scheduling delays cross a second boundary, which would not exercise the collision.
    for attempt in range(3):
        while time.time() % 1 > 0.15:
            time.sleep(0.01)
        with log.open("w") as output_file, subprocess.Popen(
            [args.lobster, "--hot-reload", "--runtime-debugger-dump", "main.lobster"],
            cwd=case, stdin=subprocess.PIPE, stdout=output_file, stderr=subprocess.STDOUT,
            text=True,
        ) as process:
            try:
                before = wait_log(process, log, stop)
                first, = case.glob("crash_stack_trace_memory_dump_*.flex")
                original = first.read_bytes()
                source.write_text(source.read_text().replace("fail(11)", "fail(22)"))
                process.stdin.write(action + "\n")
                process.stdin.flush()
                wait_log(process, log, stop, len(before))
                process.stdin.write(":quit\n")
                process.stdin.flush()
                assert process.wait(timeout=10) == 1, log.read_text()
            finally:
                if process.poll() is None:
                    process.kill()
        output = log.read_text()
        assert output.count(f"hot reload: pid {process.pid}\n") == 2, output
        timestamps = re.findall(r"crash_stack_trace_memory_dump_([\d-]+)_\d+_\d+\.flex "
                                r"written succesfully", output)
        assert len(timestamps) == 2, output
        dumps = list(case.glob("crash_stack_trace_memory_dump_*.flex"))
        if timestamps[0] == timestamps[1]:
            assert len(dumps) == 2 and first.read_bytes() == original, output
            assert sorted(decode_dump(path)[1][1]["n"] for path in dumps) == [11, 22], output
            return
        for path in dumps:
            path.unlink()
        source.write_text(source.read_text().replace("fail(22)", "fail(11)"))
    raise AssertionError(f"Could not exercise same-second {action!r}: {output}")


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("lobster", type=lambda p: Path(p).resolve())
parser.add_argument("--native", action="append", nargs=2, default=[], metavar=("LEVEL", "EXE"))
parser.add_argument("--native-lines", action="append", nargs=2, default=[],
                    metavar=("FIXTURE", "EXE"), help="a --runtime-debug-dump build of a line case")
parser.add_argument("--case", choices=("safety", "inline", "shadow", "worker", "pak", "lines",
                                       "names", "folder", "manual-name", "manual-records"))
args = parser.parse_args()
fixtures = Path(__file__).with_name("cases")

with tempfile.TemporaryDirectory(prefix="lobster-dump-") as tmp:
    root = Path(tmp)
    # Keep the reader in the directory of the dump so read_file resolves the filename there.
    def new_case(name, fixture="dump_safety"):
        case = root / name
        case.mkdir()
        shutil.copyfile(fixtures / f"{fixture}.lobster", case / "main.lobster")
        (case / reader).write_text('let data = read_file(command_line_arguments()[0])\n'
                                   'assert data\n'
                                   'let json, err = flexbuffers_binary_to_json(data, true, "")\n'
                                   'assert not err\n'
                                   'print json\n')
        return case

    reader = "read_dump.lobster"
    levels = ("debug-dump", "debugger-dump")
    if args.case in (None, "safety"):
        expected = {}
        for level in ("default", *levels, "debugger"):
            flags = [] if level == "default" else [f"--runtime-{level}"]
            program_args = ["--", "keep"] if level == "debugger" else []
            expected[level] = test_error([args.lobster, *flags, "main.lobster", *program_args],
                                         new_case(level), level)

        for compile_level in ("debug", "debug-dump"):
            case = new_case(f"rpak-{compile_level}")
            run([args.lobster, "--rpak", f"--runtime-{compile_level}", "main.lobster"], case, 0)
            test_error([args.lobster, "--runtime-debugger-dump"], case, "debugger-dump",
                       use_records=compile_level == "debug-dump")

        for level, exe in args.native:
            case = new_case(f"native-{level}")
            program = case / Path(exe).name
            # Native binaries write to their executable directory, not the working directory.
            shutil.copy2(exe, program)
            program_args = ["keep"] if level == "debugger" else []
            output = test_error([program, *program_args], case, level)
            if level in ("default", "debugger"):
                assert output == expected[level], (output, expected[level])

    if args.case in (None, "inline"):
        for fixture, forbidden, line in (("dump_inline_next", "next", 4),
                                         ("dump_inline_future", "future", 4),
                                         ("dump_inline_top", "future", 4)):
            for level in levels:
                for backend in ([], ["--mir"]):
                    case = new_case(f"{fixture}-{level}-{'mir' if backend else 'tcc'}", fixture)
                    test_inline(case, forbidden, line, level, backend)

    if args.case in (None, "shadow"):
        if sys.platform == "win32":  # The JIT has no hot reload session on Windows.
            print("SKIP: :locals comparison needs hot reload")
        else:
            test_session(new_case("shadow", "dump_shadow"), "recurse", (0, 1, 2), ":quit")
            test_session(new_case("shadow-continue", "dump_shadow_continue"), "go", (0, 1, 2), ":c")
            test_session(new_case("shadow-callback", "dump_shadow_callback"), "go", (0, 2, 4), ":quit")

    if args.case in (None, "worker"):
        for flags in ([[]] if sys.platform == "win32" else [[], ["--hot-reload"]]):
            case = new_case("worker-hot" if flags else "worker", "dump_worker")
            output = run([args.lobster, *flags, "--runtime-debugger-dump", "main.lobster"], case, 0)
            assert "worker error:" in output and "\nend\n" in output, output
            assert "debug: stopped" not in output, output
            dump = read_dump(case, output)
            assert "assertion failed: live > 100" in dump[0], dump

    if args.case in (None, "pak"):
        for compile_level in ("default", "asserts", "no-asserts"):
            flags = [] if compile_level == "default" else [f"--runtime-{compile_level}"]
            for level in levels:
                case = new_case(f"rpak-{compile_level}-{level}", "dump_pak")
                run([args.lobster, "--rpak", *flags, "main.lobster"], case, 0)
                output = run([args.lobster, f"--runtime-{level}"], case, 1)
                assert "index 2 out of range" in output, output
                dump = read_dump(case, output)
                assert len(dump) == 1 and "index 2 out of range" in dump[0], dump

    if args.case in (None, "lines"):
        for fixture in LINE_CASES:
            for level in levels:
                for backend in ([], ["--mir"]):
                    case = new_case(f"{fixture}-{level}-{'mir' if backend else 'tcc'}", fixture)
                    test_lines(case, [args.lobster, *backend, f"--runtime-{level}", "main.lobster"],
                               fixture)
            if sys.platform != "win32" and fixture in LOOP_LOCALS:
                test_loop_session(new_case(f"{fixture}-session", fixture), fixture)
            if sys.platform != "win32" and fixture in ("dump_loop", "dump_static"):
                # A debugger session shows the same line.
                case = new_case(f"{fixture}-session", fixture)
                with subprocess.Popen([args.lobster, "--hot-reload", "--runtime-debugger",
                                       "main.lobster"], cwd=case, stdin=subprocess.PIPE,
                                      stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                      text=True) as process:
                    output = process.communicate(":bt\n:quit\n", timeout=10)[0]
                assert "#0 __top_level_expression main.lobster:2\n" in output, output
        for fixture, exe in args.native_lines:
            case = new_case(f"native-{fixture}", fixture)
            program = case / Path(exe).name
            shutil.copy2(exe, program)
            test_lines(case, [program], fixture)

    if args.case in (None, "names"):
        # Errors in the same second: two workers, and two runs.
        case = new_case("names-workers", "dump_workers")
        run([args.lobster, "--runtime-debug-dump", "main.lobster"], case, 0)
        assert len(list(case.glob("crash_stack_trace_memory_dump_*.flex"))) == 2
        case = new_case("names-runs", "dump_top")
        command = [args.lobster, "--runtime-debug-dump", "main.lobster"]
        processes = [subprocess.Popen(command, cwd=case, stdout=subprocess.DEVNULL,
                                      stderr=subprocess.DEVNULL) for _ in range(2)]
        assert [p.wait(timeout=10) for p in processes] == [1, 1]
        assert len(list(case.glob("crash_stack_trace_memory_dump_*.flex"))) == 2
        if sys.platform != "win32":
            test_restart(new_case("names-restart"), ":restart")
            test_restart(new_case("names-reload"), ":reload\n:c")
            # A worker error while the main thread is stopped.
            case = new_case("names-stopped", "dump_while_stopped")
            log = case / "session.log"
            with log.open("w") as output_file, subprocess.Popen(
                [args.lobster, "--hot-reload", "--runtime-debugger-dump", "main.lobster"],
                cwd=case, stdin=subprocess.PIPE, stdout=output_file, stderr=subprocess.STDOUT,
                text=True,
            ) as process:
                try:
                    wait_log(process, log, "debug: stopped at ")
                    (case / "release").write_text("1")
                    # The worker reports its error only after the main thread ends.
                    deadline = time.monotonic() + 5
                    while (len(list(case.glob("crash_stack_trace_memory_dump_*.flex"))) < 2 and
                           time.monotonic() < deadline):
                        time.sleep(0.01)
                    process.stdin.write(":quit\n")
                    process.stdin.flush()
                    process.wait(timeout=10)
                finally:
                    if process.poll() is None:
                        process.kill()
            dumps = list(case.glob("crash_stack_trace_memory_dump_*.flex"))
            assert len(dumps) == 2, (dumps, log.read_text())

    if args.case in (None, "folder"):
        # A folder that cannot be written: the working folder, then the temp folder.
        def folder_case(name, readonly, command, cwd, folders):
            env = dict(os.environ, TMPDIR=str(temp), TMP=str(temp), TEMP=str(temp))
            for d in readonly:
                d.chmod(0o555)
            try:
                with subprocess.Popen(command, cwd=cwd, env=env, stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT, text=True) as process:
                    output = process.communicate(timeout=10)[0]
            finally:
                for d in readonly:
                    d.chmod(0o755)
            assert process.returncode == 1, output
            dumps = [d for f in folders for d in f.glob("crash_stack_trace_memory_dump_*.flex")]
            if name == "none":
                assert not dumps and "failed to write! tried:" in output, (dumps, output)
                # The working folder may be printed with symlinks already resolved.
                tried = re.findall(r"^    (.+[/\\]crash_stack_trace_memory_dump_.*\.flex)$",
                                   output, re.MULTILINE)
                assert {Path(path).resolve().parent for path in tried} == {
                    folder.resolve() for folder in folders
                }, output
                return None
            assert len(dumps) == 1, (name, dumps, output)
            dump = dumps[0].resolve()
            assert written_dump_path(output) == dump, output
            dumps[0].unlink()
            return dump.parent

        temp = root / "folder-temp"
        temp.mkdir()
        if sys.platform != "win32":  # chmod does not make a Windows folder read-only.
            source = new_case("folder-source", "dump_top")
            cwd = root / "folder-cwd"
            cwd.mkdir()
            command = [args.lobster, "--runtime-debug-dump", str(source / "main.lobster")]
            folders = (source, cwd, temp)
            assert folder_case("source", [], command, cwd, folders) == source.resolve()
            assert folder_case("cwd", [source], command, cwd, folders) == cwd.resolve()
            assert folder_case("temp", [source, cwd], command, cwd, folders) == temp.resolve()
            folder_case("none", [source, cwd, temp], command, cwd, folders)
            for level, exe in args.native:
                if level == "debug-dump":
                    folder = root / "folder-exe"
                    folder.mkdir()
                    shutil.copy2(exe, folder)
                    command = [folder / Path(exe).name]
                    folders = (folder, cwd, temp)
                    assert folder_case("exe", [folder], command, cwd, folders) == cwd.resolve()

    if args.case == "manual-name":
        for level in ("default", "stack-traces"):
            case = new_case(f"manual-{level}", "dump_manual")
            flags = [] if level == "default" else ["--runtime-stack-traces"]
            output = run([args.lobster, *flags, "main.lobster"], case, 0)
            assert output.endswith("manual\n8\n"), output
            if not flags:
                assert not list(case.glob("*.flex")) and output == "manual\n8\n", output
            else:
                dump, = case.glob("*.flex")
                assert re.fullmatch(r"crash_stack_trace_memory_dump_[\d-]+\.flex", dump.name), output
                assert output.startswith(f"{dump.name} written succesfully\n"), output
        if sys.platform != "win32":
            cwd = root / "manual-cwd"
            cwd.mkdir()
            case = new_case("manual-readonly", "dump_manual")
            case.chmod(0o555)
            try:
                output = run([args.lobster, "--runtime-stack-traces", case / "main.lobster"], cwd, 0)
            finally:
                case.chmod(0o755)
            assert not list(cwd.glob("*.flex")) and not list(case.glob("*.flex")), output
            assert re.fullmatch(r"crash_stack_trace_memory_dump_[\d-]+\.flex failed to write!\n"
                                r"manual\n8\n", output), output

    if args.case == "manual-records":
        for level, flags in [(level, [f"--runtime-{level}"]) for level in levels] + [
                ("debugger-session", ["--hot-reload", "--runtime-debugger"])]:
            case = new_case(f"manual-{level}", "dump_manual")
            output = run([args.lobster, *flags, "main.lobster"], case, 0)
            if level in levels:
                assert written_dump_path(output).parent == case.resolve(), output
            dump = read_dump(case, output)
            assert dump[0] == "called from write_debug_dump()", dump
            assert dump[1] == ["string.run[main.lobster:2]", {"name": "<borrowed>"}], dump

print("PASS: dump and debugger error checks")
