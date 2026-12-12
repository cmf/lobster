"""Drive the debugger over an open stdin pipe, with responses on stderr."""

import subprocess
import sys
import time
from pathlib import Path


PROMPT = "(debug)\n"
WAITING = "hot reload: waiting for a reload request\n"
RELOADED = "hot reload: reloaded\n"
QUEUED = "debug: reload requested\n" + PROMPT
SOURCE = Path("main.lobster")
OUT, ERR = Path("out"), Path("out.err")


def replace_source(text):
    path = Path("main.next")
    path.write_text(text)
    path.replace(SOURCE)


class Session:
    def __init__(self, binary, source):
        SOURCE.write_text(source)
        with OUT.open("wb") as out, ERR.open("wb") as err:
            self.process = subprocess.Popen(
                [binary, "--hot-reload", "--runtime-debugger", str(SOURCE)],
                stdin=subprocess.PIPE, stdout=out, stderr=err)
        self.err_offset = 0

    def __enter__(self):
        try:
            self.expect_err(f"hot reload: pid {self.process.pid}\n")
        except BaseException:
            self.__exit__()
            raise
        return self

    def __exit__(self, *_exc):
        self.process.kill()
        self.process.wait()
        self.process.stdin.close()

    def send(self, *commands):
        self.process.stdin.write(("\n".join(commands) + "\n").encode())
        self.process.stdin.flush()

    def wait(self, condition, description):
        end = time.monotonic() + 5
        while not condition():
            if self.process.poll() is not None:
                assert condition(), f"exit before {description}"
                return
            assert time.monotonic() < end, f"timed out waiting for {description}"
            time.sleep(0.01)

    def expect_err(self, expected):
        def complete():
            actual = ERR.read_text()[self.err_offset:]
            assert expected.startswith(actual) or actual.startswith(expected), repr(actual)
            return actual.startswith(expected)
        self.wait(complete, repr(expected))
        self.err_offset += len(expected)

    def stopped(self, location, reason="breakpoint()"):
        self.expect_err(f"debug: stopped at main.lobster:{location} ({reason})\n" + PROMPT)

    def reply(self, command, response=""):
        self.send(command)
        self.expect_err(response + PROMPT)

    def exit(self, output, status=0):
        assert self.process.wait(timeout=5) == status
        assert OUT.read_text() == output, OUT.read_text()
        assert ERR.read_text()[self.err_offset:] == "", ERR.read_text()


def stack(binary):
    with Session(binary, r'''struct Pair:
    x:int
    y:float
class Outer:
    children:[[int]]

def leaf(p:Pair, text:string):
    let obj = Outer { [[7]] }
    breakpoint()
    print "leaf {p.x} {text} {obj.children[0][0]}"
def identity(p:Pair): return p

def parent(n:int):
    let pair = Pair { n, 2.5 }
    leaf(identity(pair), "hi\nthere")
    breakpoint()
    print "parent {pair.x}"

parent(9)
''') as s:
        s.stopped("9 in leaf")
        assert not OUT.read_text()
        s.reply(":bt", "#0 leaf main.lobster:9\n#1 parent main.lobster:15\n"
                       "#2 __top_level_expression main.lobster:19\n")
        s.reply(":locals", 'p = Pair{9, 2.5}\ntext = <borrowed>\nobj = Outer{[..]}\n')
        s.reply(":frame 1")
        s.reply(":frame 100000000000000000000", "debug error: frame out of range\n")
        s.reply(":frame 0junk", "debug error: frame out of range\n")
        s.reply(":locals", "n = 9\npair = Pair{9, 2.5}\n")
        s.reply("4 + 5", "debug error: not a debugger command\n")
        s.reply(":c")
        s.stopped("16 in parent")
        s.reply(":locals", "n = 9\npair = Pair{9, 2.5}\n")
        s.reply(":c")
        s.exit("leaf 9 hi\nthere 7\nparent 9\n")


def captured(binary):
    with Session(binary, '''def recurse(n:int) -> void:
    let captured = string(n)
    def show(): print captured
    if n:
        recurse(n - 1)
    else:
        breakpoint()
    show()
recurse(2)
''') as s:
        s.stopped("7 in recurse")
        s.reply(":locals", 'n = 0\ncaptured = "0"\n')
        s.reply(":frame 1")
        s.reply(":locals", "debug error: local captured is shadowed in a newer frame\n")
        s.reply(":p captured", "debug error: local is shadowed in a newer frame\n")
        s.reply(":set captured = 4", "debug error: local is shadowed in a newer frame\n")
        s.reply(":c")
        s.exit("0\n1\n2\n")


def reload(binary):
    with Session(binary, '''def active():
    breakpoint()
    print "old frame"
    flush_output()
    while not exists_file("poll"): pass()

def run():
    active()
    while not hot_reload(): pass()
run()
''') as s:
        s.stopped("2 in active")
        replace_source('def active(): print "new frame"\ndef run(): active()\nrun()\n')
        s.send(":reload")
        s.expect_err(QUEUED)
        # The same live stop can still answer commands. No candidate has been applied.
        s.reply(":bt", "#0 active main.lobster:2\n#1 run main.lobster:8\n"
                       "#2 __top_level_expression main.lobster:10\n")
        assert not OUT.read_text()
        s.reply(":c")
        s.wait(lambda: OUT.read_text() == "old frame\n", "old frame to complete")
        assert RELOADED not in ERR.read_text()
        Path("poll").touch()
        s.expect_err(RELOADED)
        s.exit("old frame\nnew frame\n")


def restart(binary):
    source = 'print "old startup"\nbreakpoint()\nprint "old continued"\n'
    with Session(binary, source) as s:
        s.stopped("2 in __top_level_expression")
        replace_source(source.replace("old", "new"))
        # Both following commands must stay in the pipe through exec.
        s.send(":restart", ":bt", ":c")
        s.expect_err(PROMPT + f"hot reload: pid {s.process.pid}\n")
        s.stopped("2 in __top_level_expression")
        s.expect_err("#0 __top_level_expression main.lobster:2\n" + PROMPT * 2)
        s.exit("old startup\nnew startup\nnew continued\n")


def error(binary, action):
    with Session(binary, 'print "startup"\ndef fail(n:int): assert n\nfail(0)\n') as s:
        s.stopped("2 in fail", "error: assertion failed: n")
        if action == "quit":
            s.reply(":quit")
            s.expect_err("Program terminated by debugger\n")
            s.exit("startup\n", 1)
            return
        replace_source('print "fixed"\n')
        if action == "reload":
            s.send(":reload")
            s.expect_err(QUEUED)
        s.reply(":locals", "n = 0\n")
        s.send(":c")
        s.expect_err(PROMPT + "VM error (main.lobster:2): assertion failed: n\n"
                     "in function int.fail[main.lobster:2]\n        n = 0\n"
                     "in function __top_level_expression[main.lobster:3]\n"
                     f"hot reload: pid {s.process.pid}\n" + WAITING)
        if action == "continue":
            assert OUT.read_text() == "startup\n"
            s.send(":reload")
        s.exit("startup\nfixed\n")


def evaluation(binary):
    with Session(binary, '''def probe(n:int) -> int:
    breakpoint()
    return n + 1

def run():
    print "ready"
    flush_output()
    while not exists_file("done"):
        if hot_reload(): return
run()
''') as s:
        s.wait(lambda: OUT.read_text() == "ready\n", "running loop")
        s.send(":bt", ":frame 0", ":locals", ":c", "probe(41)")
        s.expect_err(("debug error: not stopped\n" + PROMPT) * 4)
        s.stopped("2 in probe")
        s.reply(":locals", "n = 41\n")
        s.reply(":c")
        s.wait(lambda: OUT.read_text() == "ready\n42\nready\n", "resumed evaluation")
        Path("done").touch()
        s.exit("ready\n42\nready\n")


def eof(binary):
    with Session(binary, '''breakpoint()
print "first resumed"
for(3): breakpoint()
print "all resumed"
''') as s:
        s.stopped("1 in __top_level_expression")
        assert not OUT.read_text()

        def final_prompts():
            count = ERR.read_text()[s.err_offset:].count(PROMPT)
            if not s.process.stdin.closed:
                # Force the process to write its final prompts and exit after the first read.
                s.process.stdin.close()
                s.process.wait(timeout=5)
            return count == 3

        s.wait(final_prompts, "3 final debugger prompts")
        for _ in range(3):
            s.stopped("3 in __top_level_expression")
        s.exit("first resumed\nall resumed\n")


def scope_loop(binary):
    # A local is shown only after its declaration ran in this activation of its scope.
    # The old values below are released objects or values of an earlier iteration.
    with Session(binary, '''struct Pair:
    a:int
    b:string
class Box:
    n:int
def run(start:int):
    var v = [Box { 1 }, Box { 2 }]
    for(v) e: print e.n
    v = []
    for(2) i:
        breakpoint()
        if i == 1: continue
        let s = "s" + string(i + start)
        let p = Pair { i, s }
        if i == 0:
            let inner = [i]
            breakpoint()
            print inner
        breakpoint()
        print p.b
    breakpoint()
run(5)
''') as s:
        s.stopped("11 in run")
        s.reply(":locals", "start = 5\nv = []\ni = 0\n")
        s.reply(":c")
        s.stopped("17 in run")
        s.reply(":locals", 'start = 5\nv = []\ni = 0\ns = "s5"\np = Pair{0, "s5"}\n'
                            "inner = [0]\n")
        s.reply(":c")
        s.stopped("19 in run")
        s.reply(":locals", 'start = 5\nv = []\ni = 0\ns = "s5"\np = Pair{0, "s5"}\n')
        s.reply(":c")
        s.stopped("11 in run")
        s.reply(":locals", "start = 5\nv = []\ni = 1\n")
        s.reply(":p s", "debug error: local s is not available here\n")
        s.reply(":set p.a = 900", "debug error: local p is not available here\n")
        s.reply(":c")
        s.stopped("21 in run")
        s.reply(":locals", "start = 5\nv = []\n")
        s.reply(":c")
        s.exit("1\n2\n[0]\ns5\n")


def scope_frames(binary):
    with Session(binary, '''def rec(n:int) -> void:
    if n == 0:
        breakpoint()
        return
    let mine = "r" + string(n)
    rec(n - 1)
    let post = mine + "!"
    print post
def run(x:int):
    breakpoint()
    let a = x + 1
    rec(a)
run(0)
''') as s:
        s.stopped("10 in run")
        s.reply(":locals", "x = 0\n")
        s.reply(":c")
        s.stopped("3 in rec")
        s.reply(":locals", "n = 0\n")
        s.reply(":frame 1")
        s.reply(":locals", 'n = 1\nmine = "r1"\n')
        s.reply(":frame 2")
        s.reply(":locals", "x = 0\na = 1\n")
        s.reply(":c")
        s.exit("r1!\n")


def scope_error(binary):
    with Session(binary, '''class Box:
    n:int
def run():
    for(2) i:
        let s = "x" + string(i)
        assert i < 1
        let b = Box { i }
        print "{s} {b.n}"
run()
''') as s:
        s.stopped("6 in run", "error: assertion failed: i < 1")
        s.reply(":locals", 'i = 1\ns = "x1"\n')
        s.reply(":quit")
        s.expect_err("Program terminated by debugger\n")
        s.exit("x0 0\n", 1)


def scope_iflet(binary):
    # A name declared in an if condition is in scope in the then branch only, although its
    # slot belongs to the enclosing block.
    with Session(binary, '''class Box:
    n:int
def run(v:[Box?]):
    for(2) i:
        if let one = v[i]:
            breakpoint()
            print one.n
        else:
            breakpoint()
        breakpoint()
    breakpoint()
run([Box { 1 }, nil])
let opt:[Box?] = [Box { 5 }]
if let top = opt[0]:
    breakpoint()
    print top.n
breakpoint()
''') as s:
        s.stopped("6 in run")
        s.reply(":locals", "v = [Box{1}, nil]\ni = 0\none = <borrowed>\n")
        s.reply(":c")
        s.stopped("10 in run")
        s.reply(":locals", "v = [Box{1}, nil]\ni = 0\n")
        s.reply(":c")
        s.stopped("9 in run")
        s.reply(":locals", "v = [Box{1}, nil]\ni = 1\n")
        s.reply(":c")
        s.stopped("10 in run")
        s.reply(":locals", "v = [Box{1}, nil]\ni = 1\n")
        s.reply(":c")
        s.stopped("11 in run")
        s.reply(":locals", "v = [Box{1}, nil]\n")
        s.reply(":c")
        s.stopped("15 in __top_level_expression")
        s.reply(":locals", "top = <borrowed>\n")
        s.reply(":c")
        s.stopped("17 in __top_level_expression")
        s.reply(":locals")
        s.reply(":c")
        s.exit("1\n5\n")


def scope_constructs(binary):
    # Each kind of scope a name can be declared in, with an if let in it.
    with Session(binary, '''class Box:
    n:int
def pair(i:int):
    return i, i + 1
def apply(x:int, g): g(x)
def run(v:[Box?], k:int):
    guard let two = v[1]:
        return
    for(v) e, i:
        if let one = e:
            print one.n
        breakpoint()
        print i
    let a, b = pair(k)
    switch k:
        case 3:
            if let c = v[0]:
                print c.n
            breakpoint()
        default:
            pass()
    apply(1) x:
        if let y = v[x]:
            print y.n
        breakpoint()
    assert let three = v[0]
    breakpoint()
    print two.n + three.n + a + b
run([Box { 1 }, Box { 2 }], 3)
''') as s:
        s.stopped("12 in run")
        s.reply(":locals", "v = <borrowed>\nk = 3\ntwo = <borrowed>\ne = <borrowed>\ni = 0\n")
        s.reply(":c")
        s.stopped("12 in run")
        s.reply(":c")
        s.stopped("19 in run")
        s.reply(":locals", "v = <borrowed>\nk = 3\ntwo = <borrowed>\na = 3\nb = 4\n")
        s.reply(":c")
        s.stopped("25 in function4")
        s.reply(":locals", "x = 1\n")
        s.reply(":c")
        s.stopped("27 in run")
        s.reply(":locals", "v = <borrowed>\nk = 3\ntwo = <borrowed>\na = 3\nb = 4\n"
                            "three = <borrowed>\n")
        s.reply(":c")
        s.exit("1\n0\n2\n1\n1\n2\n10\n")


def scope_iflet_freed(binary):
    # The slot of a borrowed if let name is not cleared when the if ends. Here the object it
    # borrowed is freed thru another reference to the vector after that, so the slot points to
    # released memory. Reading it ended the process.
    with Session(binary, '''class Box:
    n:int
    name:string
class Holder:
    v:[Box?]
def run(a:[Box?], h:Holder):
    if let one = a[0]:
        print one.n
    h.v.pop()
    h.v.pop()
    breakpoint()
    print a.length
let vec:[Box?] = [Box { 1, "one" + string(1) }, Box { 2, "two" + string(2) }]
run(vec, Holder { vec })
''') as s:
        s.stopped("11 in run")
        s.reply(":locals", "a = <borrowed>\nh = Holder{[]}\n")
        s.reply(":c")
        s.exit("1\n0\n")


def scope_predecl(binary):
    # A pre-declared name is readable only after the declaration that initializes it, as the
    # compiler decides. Before that its slot holds 0 or nil, also for a non-nilable type.
    with Session(binary, '''var n:int
var label:string
def stop_here(): breakpoint()
breakpoint()
stop_here()
for(2) i:
    breakpoint()
    print i
var n:int = 7
var label:string = "ready"
n++
label += "!"
breakpoint()
print label + string(n)
''') as s:
        s.stopped("4 in __top_level_expression")
        s.reply(":locals")
        s.reply(":p n", "debug error: global n is not available here\n")
        s.reply(":set n = 17", "debug error: global n is not available here\n")
        s.reply(":c")
        s.stopped("3 in stop_here")
        s.reply(":frame 1")
        s.reply(":locals")
        s.reply(":c")
        s.stopped("7 in __top_level_expression")
        s.reply(":locals", "i = 0\n")
        s.reply(":c")
        s.stopped("7 in __top_level_expression")
        s.reply(":locals", "i = 1\n")
        s.reply(":c")
        s.stopped("13 in __top_level_expression")
        s.reply(":locals", 'n = 8\nlabel = "ready!"\n')
        s.reply(":c")
        s.exit("0\n1\nready!8\n")


EVAL_SOURCE = '''import helper
def early():
    breakpoint()
def run():
    print "ready"
    flush_output()
    while not exists_file("done"):
        if hot_reload(): return
run()

def later():
    breakpoint()
def fails(): assert false
later()
'''


def eval_lines(binary):
    # The evaluated line is compiled before the running statement on line 9. Stops report
    # the lines of the real files. The evaluated line's own frame reports line 9.
    Path("helper.lobster").write_text('def helper_stop():\n    breakpoint()\n')
    with Session(binary, EVAL_SOURCE) as s:
        s.wait(lambda: OUT.read_text() == "ready\n", "running loop")
        s.send("later()")
        s.stopped("12 in later")
        s.reply(":bt", "#0 later main.lobster:12\n#1 __top_level_expression main.lobster:9\n")
        s.reply(":c")
        s.send("early()")
        s.stopped("3 in early")
        s.reply(":bt", "#0 early main.lobster:3\n#1 __top_level_expression main.lobster:9\n")
        s.reply(":c")
        s.send("helper_stop()")
        s.expect_err("debug: stopped at helper.lobster:2 in helper_stop (breakpoint())\n" + PROMPT)
        s.reply(":bt", "#0 helper_stop helper.lobster:2\n"
                       "#1 __top_level_expression main.lobster:9\n")
        s.reply(":c")
        s.send("breakpoint()")
        s.stopped("9 in __top_level_expression")
        s.reply(":c")
        # The control: the same stop without an evaluation.
        s.wait(lambda: OUT.read_text() == "ready\n" * 5, "resumed evaluations")
        Path("done").touch()
        s.stopped("12 in later")
        s.reply(":bt", "#0 later main.lobster:12\n#1 __top_level_expression main.lobster:14\n")
        s.reply(":c")
        s.exit("ready\n" * 5)


def eval_error(binary):
    Path("helper.lobster").write_text('def helper_stop(): pass()\n')
    with Session(binary, EVAL_SOURCE) as s:
        s.wait(lambda: OUT.read_text() == "ready\n", "running loop")
        s.send("fails()")
        s.stopped("13 in fails", "error: assertion failed: false")
        s.reply(":bt", "#0 fails main.lobster:13\n#1 __top_level_expression main.lobster:9\n")
        s.reply(":quit")
        s.expect_err("Program terminated by debugger\n")
        s.exit("ready\n", 1)


PATH_SOURCE = '''enum Shade:
    light
    dark
struct Point:
    x:int
    y:float
struct Entry:
    coords:Point
    state:Shade
class World:
    grid:[[Entry]]
    label:string
    missing:World? = nil
    packed:int<8> = -5
    neighbor:int<8> = 6
let world = World { [[Entry { Point { 7, 2.5 }, light }]], "garden" }
var total = 6

def stop(): breakpoint()
def run(n:int):
    let local = Point { n + 1, 1.25 }
    var count = n + 2
    var ready = false
    if n == 0: ready = true
    print n
    print local
    print local.y
    print count
    print ready
    print world.grid[0][0]
    print world.grid[0][0].coords.x
    print world.grid[0][0].state
    print world.label
    print world.packed
    print total
    stop()
    count++
    total++
    print n
    print local
    print count
    print ready
    print world.grid[0][0]
    print world.label
    print world.packed
    print world.neighbor
    print total
run(9)
'''


def paths(binary):
    with Session(binary, PATH_SOURCE) as s:
        s.stopped("19 in stop")
        s.reply(":p world.label", "garden\n")
        s.reply(":p total", "6\n")
        s.reply(":set total = 17")
        s.reply(":frame 1")
        paths = ["n", "local", "local.y", "count", "ready", "world.grid[0][0]",
                 "world.grid[0][0].coords.x", "world.grid[0][0].state", "world.label",
                 "world.packed"]
        before = ["9", "Point{10, 1.25}", "1.25", "11", "false", "Entry{Point{7, 2.5}, light}",
                  "7", "light", "garden", "-5"]
        for path, value in zip(paths, before):
            s.reply(f":p {path}", value + "\n")
        for path, value in [("n", "12"), ("local.y", "-3.5"), ("count", "8"),
                            ("world.grid[0][0].coords.x", "88"), ("ready", "true"),
                            ("world.grid[0][0].state", "dark")]:
            s.reply(f":set {path} = {value}")
            s.reply(f":p {path}", value + "\n")
        s.reply(":set world.grid[0][0].state = 0")
        s.reply(":p world.grid[0][0].state", "light\n")
        for command, error in [
            (":p world.unknown", "unknown field"),
            (":p world.missing.label", "nil reference"),
            (":p world.grid[2]", "index out of range"),
            (":p world.grid[-1]", "index out of range"),
            (":p world.grid[9999999999999999999999]", "expected an integer index"),
            (":p world.grid[0", "expected a closing bracket"),
            (":p world.grid[0][0].coords()", "invalid path"),
            (":set world.label = 4", "expected a scalar slot"),
            (":set world.grid[0] = 4", "expected a scalar slot"),
            (":set world.missing = nil", "expected a scalar slot"),
            (":set world.packed = 7", "expected a scalar slot"),
            (":set local = 4", "expected a scalar slot"),
            (":set n = 3.25", "expected an int"),
            (":set n = 9223372036854775808", "expected an int"),
            (":set local.y = 7", "expected a float"),
            (":set ready = 3", "expected an enum value"),
            (":set world.grid[0][0].state = unknown", "expected an enum value"),
        ]:
            s.reply(command, f"debug error: {error}\n")
        s.reply(":c")
        # The first prints match :p exactly. The final prints prove the writes reached
        # live storage, refused writes left it unchanged, and VM exit reports no leaks.
        s.exit("\n".join(before + ["6", "12", "Point{10, -3.5}", "9", "true",
                                    "Entry{Point{88, 2.5}, light}", "garden", "-5", "6", "18", ""]))


def borrowed(binary):
    # The vector used to own the borrowed Box; do not read it after the pop.
    with Session(binary, '''class Box:
    n:int
    name:string
class Holder:
    v:[Box]
def run(v:[Box], holder:Holder, one:Box, owned:Box, k:int):
    let local = v[0]
    print local.n + one.n
    holder.v.pop()
    holder.v.pop()
    owned = Box { owned.n + 1, "safe" }
    breakpoint()
    print v.length + owned.n + k
let vec = [Box { 1, "one" + string(1) }, Box { 2, "two" + string(2) }]
run(vec, Holder { vec }, vec[0], Box { 3, "owned" }, 7)
''') as s:
        s.stopped("12 in run")
        s.reply(":locals", 'v = <borrowed>\nholder = <borrowed>\none = <borrowed>\n'
                            'owned = Box{4, "safe"}\nk = 7\nlocal = <borrowed>\n')
        s.reply(":p one", "debug error: borrowed local\n")
        s.reply(":p local.name", "debug error: borrowed local\n")
        s.reply(":set local.n = 4", "debug error: borrowed local\n")
        s.reply(":p owned.name", "safe\n")
        s.reply(":p k", "7\n")
        s.reply(":c")
        s.exit("2\n11\n")


def path_local_names(binary):
    with Session(binary, '''import match

def run(n:int):
    let score = 11
    breakpoint()
    if n:
        breakpoint()
        var count = n + 1
        breakpoint()
        count++
        print count
    breakpoint()
    let i = 7
    print score + i
var score = 99
var count = 42
run(1)
score++
count++
print score
print count
''') as s:
        s.stopped("5 in run")
        for name in ("score", "count", "i"):
            unavailable = f"debug error: local {name} is not available here\n"
            s.reply(f":p {name}", unavailable)
            s.reply(f":set {name} = 7", unavailable)
        s.reply(":p absent", "debug error: unknown name\n")
        s.reply(":c")
        s.stopped("7 in run")
        s.reply(":p count", "debug error: local count is not available here\n")
        s.reply(":c")
        s.stopped("9 in run")
        s.reply(":p count", "2\n")
        s.reply(":set count = 7")
        s.reply(":c")
        s.stopped("12 in run")
        s.reply(":set count = 7", "debug error: local count is not available here\n")
        s.reply(":c")
        s.exit("8\n18\n100\n43\n")


def path_namespace(binary):
    Path("part.lobster").write_text('''namespace part
var score = 32
private var secret = 71

def earlier():
    breakpoint()
    print fallback
var fallback = 91

var token = 40
token++
enum Choice:
    token = 9

def inspect():
    breakpoint()
    score++
    secret++
    print score
    print secret
    print token
''')
    with Session(binary, '''var fallback = 15
import .part
var score = 11
var secret = 21
part.inspect()
part.earlier()
breakpoint()
score++
secret++
fallback++
part.fallback++
print score
print secret
''') as s:
        s.expect_err("debug: stopped at part.lobster:16 in part.inspect (breakpoint())\n" + PROMPT)
        s.reply(":p score", "32\n")
        s.reply(":p secret", "71\n")
        refused = "debug error: name token can refer to a value without a variable slot\n"
        s.reply(":p token", refused)
        s.reply(":set token = 1", refused)
        s.reply(":p part.score", "32\n")
        s.reply(":set part.score = 51")
        s.reply(":p part.score", "51\n")
        s.reply(":frame 1")
        s.reply(":p score", "11\n")
        s.reply(":p secret", "21\n")
        s.reply(":p part.score", "51\n")
        s.reply(":c")
        s.expect_err("debug: stopped at part.lobster:6 in part.earlier (breakpoint())\n" + PROMPT)
        s.reply(":p fallback", "15\n")
        unavailable = "debug error: qualified name part.fallback is not available here\n"
        check_paths_refused(s, unavailable, "part.fallback")
        s.reply(":c")
        s.stopped("7 in __top_level_expression")
        s.reply(":p part.score", "52\n")
        s.reply(":p part.secret", "debug error: qualified name part.secret is not available here\n")
        s.reply(":c")
        s.exit("52\n72\npart.token\n15\n12\n22\n")



def check_paths_refused(session, response, *paths):
    for path in paths:
        session.reply(f":p {path}", response)
        session.reply(f":set {path} = 77", response)


def path_qualified_captured(binary):
    with Session(binary, '''class Box:
    score:int

def outer(n:int):
    let part = [Box { n }]
    def inner():
        breakpoint()
        print part[0].score
    inner()
namespace part
var score = 32
namespace
outer(11)
part.score++
print part.score
''') as s:
        s.stopped("7 in inner")
        unavailable = "debug error: local part is not available here\n"
        check_paths_refused(s, unavailable, "part", "part[0].score")
        check_paths_refused(s, "debug error: local name part collides with global part.score\n",
                            "part.score")
        s.reply(":frame 1")
        s.reply(":p part[0].score", "11\n")
        s.reply(":set part[0].score = 61")
        s.reply(":c")
        s.exit("61\n33\n")


def path_qualified_local(binary):
    # In this order, the compiler reads the field of the local `part`.
    with Session(binary, '''class Box:
    score:int

def run(n:int):
    let part = Box { n }
    breakpoint()
    print part.score
namespace part
var score = 32
namespace
run(11)
part.score++
print part.score
''') as s:
        s.stopped("6 in run")
        check_paths_refused(s, "debug error: local name part collides with global part.score\n",
                            "part.score")
        s.reply(":c")
        s.exit("11\n33\n")

    # Without a collision or a known namespace prefix, this is an ordinary field.
    with Session(binary, '''struct Box:
    score:int

def run(part:Box):
    breakpoint()
    print part.score
run(Box { 11 })
''') as s:
        s.stopped("5 in run")
        s.reply(":p part.score", "11\n")
        s.reply(":set part.score = 61")
        s.reply(":c")
        s.exit("61\n")


def path_qualified_token(binary):
    # The compiler reads the global. `part.other` joins too, but names no variable.
    with Session(binary, '''namespace part
var score = 32
namespace
struct Box:
    score:int
    other:int

def run(part:Box):
    breakpoint()
    print part.score
    print (part).score
    print (part).other
run(Box { 11, 12 })
part.score++
print part.score
''') as s:
        s.stopped("9 in run")
        check_paths_refused(s, "debug error: qualified name part.other is not available here\n",
                            "part.other")
        check_paths_refused(s, "debug error: local name part collides with global part.score\n",
                            "part.score")
        s.reply(":c")
        s.exit("32\n11\n12\n33\n")


def path_qualified_scope(binary):
    with Session(binary, '''struct Box:
    score:int

def run(n:int):
    breakpoint()
    if n:
        var part = Box { n }
        part.score++
        print part.score
    breakpoint()

def folded():
    let part = 11
    breakpoint()
    print part
namespace part
var score = 32
namespace
run(1)
folded()
part.score++
print part.score
''') as s:
        for location in ("5 in run", "10 in run", "14 in folded"):
            s.stopped(location)
            check_paths_refused(s, "debug error: local name part collides with global part.score\n",
                                "part.score")
            check_paths_refused(s, "debug error: local part is not available here\n", "part")
            s.reply(":c")
        s.exit("2\n11\n33\n")


def path_qualified_non_slot(binary):
    with Session(binary, '''namespace part
var score = 32
namespace

enum Choice:
    part = 9

def run():
    breakpoint()
run()
breakpoint()
part.score++
print part.score
''') as s:
        s.stopped("9 in run")
        for frame in (0, 1):
            s.reply(f":frame {frame}")
            check_paths_refused(s, "debug error: non-slot name part collides with global part.score\n",
                                "part.score")
        s.reply(":c")
        s.stopped("11 in __top_level_expression")
        check_paths_refused(s, "debug error: non-slot name part collides with global part.score\n",
                            "part.score")
        s.reply(":c")
        s.exit("33\n")


def path_static_late(binary):
    with Session(binary, '''struct Box:
    score:int
def run():
    static part = Box { 11 }
    breakpoint()
    print part.score
    (part).score++
namespace part
var score = 32
namespace
run()
part.score++
print part.score
''') as s:
        s.stopped("5 in run")
        check_paths_refused(s, "debug error: non-slot name part collides with global part.score\n",
                            "part.score")
        s.reply(":p part", "debug error: name part can refer to a value without a variable slot\n")
        s.reply(":c")
        s.exit("11\n33\n")


def path_static_early(binary):
    with Session(binary, '''namespace part
var score = 32
namespace
struct Box:
    score:int
def run():
    static part = Box { 11 }
    breakpoint()
    print part.score
    print (part).score
    (part).score++
run()
part.score++
print part.score
''') as s:
        s.stopped("8 in run")
        check_paths_refused(s, "debug error: non-slot name part collides with global part.score\n",
                            "part.score")
        s.reply(":c")
        s.exit("32\n11\n33\n")


def path_static_scopes(binary):
    namespace = "namespace part\nvar score = 32\nnamespace\n"
    for before in (False, True):
        for start, frame, end in (
            ("def outer():\n    def inner():\n", "inner", "    inner()\n"),
            ("def outer():\n    let block = fn():\n", "function2", "    block()\n"),
            ("for(1):\n    if true:\n", "__top_level_expression", ""),
        ):
            source = (namespace if before else "") + start + '''        static part = 11
        breakpoint()
        print part
        part++
''' + end
            line = next(i for i, text in enumerate(source.splitlines(), 1) if "breakpoint()" in text)
            if not before:
                source += namespace
            if end:
                source += "outer()\n"
            source += "part.score++\nprint part.score\n"
            with Session(binary, source) as s:
                s.stopped(f"{line} in {frame}")
                check_paths_refused(s, "debug error: non-slot name part collides with global part.score\n",
                                    "part.score")
                check_paths_refused(s, "debug error: name part can refer to a value without a variable slot\n",
                                    "part")
                s.reply(":c")
                s.exit("11\n33\n")


def path_top_later(binary):
    namespace = "namespace part\nvar score = 32\nnamespace\n"
    body = "breakpoint()\nvar part = 11\npart++\nprint part\n"
    for before in (False, True):
        source = namespace + body if before else body + namespace
        with Session(binary, source + "part.score++\nprint part.score\n") as s:
            s.stopped(f"{4 if before else 1} in __top_level_expression")
            check_paths_refused(s, "debug error: global part is not available here\n", "part")
            check_paths_refused(s, "debug error: global name part collides with global part.score\n",
                                "part.score")
            s.reply(":c")
            s.exit("12\n33\n")


def check_declaration_collisions(binary, cases, kind):
    namespace = "namespace part\nvar score = 32\nnamespace\n"
    for before in (False, True):
        for body, frame in cases:
            source = (namespace if before else "") + body
            if not before:
                # Leave the function's spelling unchanged but initialize the global before calling it.
                head, run = source.rstrip().rsplit("\n", 1)
                source = head + "\n" + namespace + run + "\n"
            line = next(i for i, text in enumerate(source.splitlines(), 1) if "breakpoint()" in text)
            with Session(binary, source + "part.score++\nprint part.score\n") as s:
                s.stopped(f"{line} in {frame}")
                check_paths_refused(s, f"debug error: {kind} name part collides with global part.score\n",
                                    "part.score")
                s.reply(":c")
                s.exit("11\n33\n")


def check_declaration_slots(binary):
    cases = [(f"def run(n:int):\n    {decl} part = n\n    breakpoint()\n"
              + ("    part++\n" if decl == "var" else "")
              + f"    print part\nrun({10 if decl == 'var' else 11})\n", "run")
             for decl in ("let", "var")]
    cases += [
        ("def run(part:int):\n    breakpoint()\n    print part\nrun(11)\n", "run"),
        ("let run = fn(part:int):\n    breakpoint()\n    print part\nrun(11)\n", "function1"),
        ("def apply(f): f(11)\ndef run():\n    apply() part:\n        breakpoint()\n"
         "        print part\nrun()\n", "function3"),
        ("def run():\n    for([11]) part:\n        breakpoint()\n        print part\nrun()\n", "run"),
        ("def run(part:int):\n    def inner():\n        breakpoint()\n        print part\n"
         "    inner()\nrun(11)\n", "inner"),
    ]
    check_declaration_collisions(binary, cases, "local")


def path_declarations(binary):
    cases = [
        ("def run():\n    if true:\n        enum Scores:\n            part = 11\n"
         "        if part: print 11\n    breakpoint()\nrun()\n", "run"),
        ("struct Box:\n    part:int\ndef run(v::Box):\n    breakpoint()\n"
         "    print part\nrun(Box { 11 })\n", "run"),
        ("class Box:\n    n:int\ndef run(v:Box):\n    switch v:\n        case Box(part):\n"
         "            breakpoint()\n            print part\nrun(Box { 11 })\n", "run"),
        ("class Box:\n    part:int\ndef run(v:Box):\n    switch v:\n        case Box::\n"
         "            breakpoint()\n            print part\nrun(Box { 11 })\n", "run"),
        ("def show() [part]:\n    breakpoint()\n    print part\n"
         "def run(part:int): show()\nrun(11)\n", "show"),
        ("def run():\n    def part(): print 11\n    breakpoint()\n    part()\nrun()\n", "run"),
        ("def run():\n    static part = 11\n    def inner():\n        breakpoint()\n"
         "        print part\n    inner()\nrun()\n", "inner"),
        ("struct Box:\n    part:int\ndef run(v::Box):\n    def inner():\n        breakpoint()\n"
         "        print part\n    inner()\nrun(Box { 11 })\n", "inner"),
    ]
    check_declaration_collisions(binary, cases, "non-slot")
    check_declaration_slots(binary)


def path_qualified_declared_local(binary):
    namespace = "namespace part\nvar score = 32\nnamespace\n"
    body = '''namespace zone
struct Box:
    score:int
def run():
    var zone.part = Box { 11 }
    breakpoint()
    print part.score
    (part).score++
namespace
'''
    for before in (True, False):
        source = namespace + body if before else body + namespace
        with Session(binary, source + "zone.run()\npart.score++\nprint part.score\n") as s:
            s.stopped(f"{9 if before else 6} in zone.run")
            check_paths_refused(s, "debug error: local name part collides with global part.score\n",
                                "part.score")
            s.reply(":p part", "zone.Box{11}\n")
            s.reply(":c")
            s.exit(f"{32 if before else 11}\n33\n")
    with Session(binary, body + "zone.run()\n") as s:
        s.stopped("6 in zone.run")
        s.reply(":p part.score", "11\n")
        s.reply(":set part.score = 77")
        s.reply(":c")
        s.exit("77\n")


def check_nested_collisions(binary, decl, kind):
    namespace = "namespace part.sub\nvar score = 32\nnamespace\n"
    body = f'''struct Box:
    score:int
def run():
    {decl} part.sub = Box {{ 11 }}
    breakpoint()
    print part.sub.score
    print (part.sub).score
    (part.sub).score++
'''
    for before in (True, False):
        # With the nested namespace first, the bare path names the global.
        # Otherwise it names the field of the declaration `part.sub`.
        source = namespace + body if before else "namespace part\nnamespace\n" + body + namespace
        with Session(binary, source + "run()\npart.sub.score++\nprint part.sub.score\n") as s:
            s.stopped(f"{8 if before else 7} in run")
            check_paths_refused(s, f"debug error: {kind} name part.sub collides with global part.sub.score\n",
                                "part.sub.score")
            s.reply(":c")
            s.exit(f"{32 if before else 11}\n11\n33\n")


def path_nested_static(binary):
    check_nested_collisions(binary, "static", "non-slot")


def path_nested_local(binary):
    check_nested_collisions(binary, "var", "local")


def path_deep_qualified(binary):
    with Session(binary, '''namespace a.b.c
var score = 32
namespace
struct Box:
    score:int
def run():
    var a.b.c = Box { 11 }
    breakpoint()
    print a.b.c.score
    print (a.b.c).score
    (a.b.c).score++
run()
a.b.c.score++
print a.b.c.score
''') as s:
        s.stopped("8 in run")
        check_paths_refused(s, "debug error: local name a.b.c collides with global a.b.c.score\n",
                            "a.b.c.score")
        s.reply(":c")
        s.exit("32\n11\n33\n")


def path_nested_bindings(binary):
    with Session(binary, '''namespace part.sub
var score = 32
namespace
struct Box:
    score:int
def param(part.sub:Box):
    breakpoint()
    print (part.sub).score
def loop():
    for([Box { 12 }]) part.sub:
        breakpoint()
        print (part.sub).score
def capture(part.sub:Box):
    def inner():
        breakpoint()
        print (part.sub).score
    inner()
param(Box { 11 })
loop()
capture(Box { 13 })
part.sub.score++
print part.sub.score
''') as s:
        for location in ("7 in param", "11 in loop", "15 in inner"):
            s.stopped(location)
            check_paths_refused(s, "debug error: local name part.sub collides with global part.sub.score\n",
                                "part.sub.score")
            s.reply(":c")
        s.exit("11\n12\n13\n33\n")


def path_nested_namespace(binary):
    with Session(binary, '''namespace part
namespace
struct Leaf:
    score:int
struct Box:
    more:Leaf
def run():
    var part.sub = Box { Leaf { 11 } }
    breakpoint()
    print part.sub.more.score
    (part.sub).more.score++
namespace part.sub.more
namespace
run()
''') as s:
        s.stopped("9 in run")
        check_paths_refused(s, "debug error: local name part.sub collides with namespace part.sub.more\n",
                            "part.sub.more", "part.sub.more.score")
        s.reply(":c")
        s.exit("11\n")


NAMESPACE_SUB = "namespace sub\nnamespace\n"
NAMESPACE_FIELD_TYPES = '''struct Leaf:
    score:int
struct Box:
    sub:Leaf
'''


def path_namespace_index(binary):
    for before in (True, False):
        # Only the first declaration order allows a second field named `sub.score`.
        # The two source prints then select different fields of the same indexed element.
        head = NAMESPACE_SUB if before else ""
        types = NAMESPACE_FIELD_TYPES + ("    sub.score:int\n" if before else "")
        body = f'''def run(n:int):
    let part = [Box {{ Leaf {{ n }}{", 42" if before else ""} }}]
    breakpoint()
    print part[0].sub.score
    print (part[0].sub).score
'''
        source = head + types + body + ("" if before else NAMESPACE_SUB) + "run(11)\n"
        with Session(binary, source) as s:
            s.stopped(f"{10 if before else 7} in run")
            s.reply(":p part[0].sub", "Leaf{11}\n")
            check_paths_refused(s, "debug error: path is ambiguous with namespace sub\n",
                                "part[0].sub.score")
            s.reply(":c")
            s.exit(f"{42 if before else 11}\n11\n")


def path_namespace_field(binary):
    with Session(binary, NAMESPACE_SUB + NAMESPACE_FIELD_TYPES + '''    sub.score:int
struct Root:
    box:Box
def run(n:int):
    let a = Box { Leaf { n }, 42 }
    let root = Root { a }
    breakpoint()
    print a.sub.score
    print (a.sub).score
    print root.box.sub.score
    print (root.box.sub).score
run(11)
''') as s:
        s.stopped("13 in run")
        check_paths_refused(s, "debug error: path is ambiguous with namespace sub\n",
                            "a.sub.score", "root.box.sub.score")
        s.reply(":c")
        s.exit("42\n11\n42\n11\n")


def path_namespace_indices(binary):
    with Session(binary, NAMESPACE_SUB + NAMESPACE_FIELD_TYPES + '''    sub.score:int
    leaf:Leaf
def run(n:int):
    let v = [[Box { Leaf { 0 }, 0, Leaf { 0 } }, Box { Leaf { n }, 42, Leaf { 23 } }]]
    breakpoint()
    print v[0][1].leaf.score
    print v[0][1].sub.score
    print (v[0][1].sub).score
run(11)
''') as s:
        s.stopped("11 in run")
        s.reply(":p v[0][1].leaf.score", "23\n")
        s.reply(":set v[0][1].leaf.score = 24")
        s.reply(":p v[0][1].leaf.score", "24\n")
        check_paths_refused(s, "debug error: path is ambiguous with namespace sub\n",
                            "v[0][1].sub.score")
        s.reply(":c")
        s.exit("24\n42\n11\n")


def path_namespace_nested_field(binary):
    with Session(binary, '''namespace a.b
namespace
struct Leaf:
    c:int
struct Inner:
    b:Leaf
struct Box:
    a:Inner
    a.b.c:int
def run(n:int):
    let v = [Box { Inner { Leaf { n } }, 42 }]
    breakpoint()
    print v[0].a.b.c
    print (v[0].a).b.c
run(11)
''') as s:
        s.stopped("12 in run")
        check_paths_refused(s, "debug error: path is ambiguous with namespace a\n",
                            "v[0].a.b.c")
        s.reply(":c")
        s.exit("42\n11\n")


def path_nilable(binary):
    with Session(binary, r'''class Item:
    text:string
class Values:
    sure:string
    text:string?
    vec:[float]?
    item:Item?
    missing:string? = nil
let v = Values { "hello!", "hello!", [1.25], Item { "x" } }
let elements = [v.text, v.missing]
var global = v.text
set_print_quoted(true)
set_print_length(5)
set_print_depth(2)
set_print_decimals(1)
if v.text and v.vec and v.item:
    breakpoint()
    print v.text
    print v.sure
    print v.vec
    print v.item
    if let first = elements[0]: print first
    if global: print global

def owned(p:string?, n:int):
    if n: p = "param" + string(n)
    var local:string? = nil
    if n: local = "local" + string(n)
    breakpoint()
    if p: print p
    if local: print local
    local = nil
owned(nil, 1)
global = nil
''') as s:
        s.stopped("17 in __top_level_expression")
        for path, text in [("v.text", '"hello"..'), ("v.sure", '"hello"..'),
                           ("v.vec", '"[1.2]"'), ("v.item", '"Item{"..'),
                           ("elements[0]", '"hello"..'), ("global", '"hello"..'),
                           ("v.missing", "nil"), ("elements[1]", "nil")]:
            s.reply(f":p {path}", text + "\n")
        s.reply(":c")
        s.stopped("29 in owned")
        s.reply(":p p", '"param"..\n')
        s.reply(":p local", '"local"..\n')
        s.reply(":c")
        s.exit('"hello"..\n"hello"..\n"[1.2]"\n"Item{"..\n"hello"..\n"hello"..\n'
               '"param"..\n"local"..\n')


def path_static_types(binary):
    with Session(binary, '''enum Shade:
    light
    dark
struct First:
    n:int
struct Second : First
class Box:
    shades:[Shade]
    codes:[int]
    cells:[First]
class BoxChild : Box
    extra = 9
let shades = [dark]
let global_shades:[int] = shades
def bools(): return [true]
def matrix(): return [[true]]
def make_box() -> Box:
    let source = [Second { 7 }]
    return BoxChild { shades, shades, source }
def run():
    let nums:[int] = bools()
    let grid:[[int]] = matrix()
    let box = make_box()
    breakpoint()
    print nums[0]
    print grid[0][0]
    print box.shades[0]
    print box.codes[0]
    print box.cells[0]
    print box.cells[0].n
    print global_shades[0]
    breakpoint()
    print nums[0]
    print box.codes[0]
    print box.cells[0]
    print global_shades[0]
run()
''') as s:
        s.stopped("24 in run")
        paths = ["nums[0]", "grid[0][0]", "box.shades[0]", "box.codes[0]", "box.cells[0]",
                 "box.cells[0].n", "global_shades[0]"]
        before = ["1", "1", "dark", "1", "First{7}", "7", "1"]
        for path, value in zip(paths, before):
            s.reply(f":p {path}", value + "\n")
        s.reply(":p box.extra", "debug error: unknown field\n")
        s.reply(":c")
        s.stopped("32 in run")
        s.reply(":set box.shades[0] = 42", "debug error: expected an enum value\n")
        s.reply(":set box.codes[0] = dark", "debug error: expected an int\n")
        s.reply(":set nums[0] = 42")
        s.reply(":set box.codes[0] = 43")
        s.reply(":p global_shades[0]", "43\n")
        s.reply(":set box.cells[0].n = 44")
        s.reply(":set global_shades[0] = 45")
        s.reply(":c")
        s.exit("\n".join(before + ["42", "45", "First{44}", "45", ""]))


def set_enum_flags(binary):
    with Session(binary, '''enum_flags de_bits2:
    de_g0 = 0
    de_g1
    de_g2
    de_g5 = 5
    de_g8

enum_flags de_bits3:
    de_hneg = -1
    de_hone

enum Plain:
    de_plain = 1

def run(g:de_bits2, h:de_bits3, p:Plain):
    breakpoint()
    print g
    g = de_g5 ^ de_g1
    print g
    breakpoint()
    print g
    g = ~de_g1
    print g
    print h + 0
    print p
run(de_g0, de_hone, de_plain)
''') as s:
        s.stopped("16 in run")
        for literal, display in [("de_g5", "5"), ("5", "5"), ("3", "de_g1|de_g2"), ("7", "7")]:
            s.reply(":set g = " + literal)
            s.reply(":p g", display + "\n")
        for literal in ("de_hneg", "-1"):
            s.reply(":set h = " + literal)
            s.reply(":p h", "-1\n")
        s.reply(":set g = 4")
        s.reply(":set g = missing", "debug error: expected an enum value\n")
        s.reply(":set p = 2", "debug error: expected an enum value\n")
        s.reply(":c")
        s.stopped("20 in run")
        s.reply(":set g = -2")
        s.reply(":c")
        s.exit("4\n4\n-2\n-2\n-1\nde_plain\n")


def set_finite_float(binary):
    with Session(binary, '''def run(x:float, expected:float):
    breakpoint()
    print x == expected
    print x > 0.0
run(1.0, 1.0e-310)
run(1.0, 4.9e-324)
run(1.0, 1.0e-400)
''') as s:
        for literal in ("1.0e-310", "4.9e-324", "1.0e-400"):
            s.stopped("2 in run")
            s.reply(":set x = " + literal)
            s.reply(":set x = 1e400", "debug error: expected a float\n")
            s.reply(":c")
        s.exit("true\ntrue\ntrue\ntrue\ntrue\nfalse\n")


def line_break_description(number, line, text, condition="", file=SOURCE):
    suffix = f" if {condition}" if condition else ""
    return f"debug: breakpoint {number} {file.absolute()}:{line}{suffix}: {text}\n"


def line_break(binary):
    helper = Path("helper.lobster")
    helper.write_text('''def check(i:int) -> bool:
    print "check {i}"
    flush_output()
    return true
def hit(n:int):
    if check(n): print "hit {n}"
    flush_output()
''')
    with Session(binary, '''import helper
def run():
    while not exists_file("go"): hot_reload()
    for(2) i: hit(i)
run()
''') as s:
        description = line_break_description(1, 6, '    if check(n): print "hit {n}"', file=helper)
        s.reply(":break helper.lobster:6", description)
        s.reply(":breaks", description)
        Path("go").touch()
        for i in range(2):
            s.expect_err("debug: stopped at helper.lobster:6 in hit (breakpoint 1)\n" + PROMPT)
            assert OUT.read_text() == "check 0\nhit 0\n" * i
            s.reply(":p n", f"{i}\n")
            s.reply(":c")
        s.exit("check 0\nhit 0\ncheck 1\nhit 1\n")


def line_condition(binary):
    with Session(binary, '''class Flags:
    gates:[bool]
let state = Flags { [false] }
def run():
    breakpoint()
    for(3) i:
        state.gates[0] = i == 1
        print i
run()
''') as s:
        s.stopped("5 in run")
        s.reply(":break main.lobster:8 if state.gates[1]",
                line_break_description(1, 8, "        print i", "state.gates[1]"))
        s.reply(":break main.lobster:8 if state.gates[ 0 ]",
                line_break_description(2, 8, "        print i", "state.gates[ 0 ]"))
        s.reply(":c")
        s.expect_err("debug error: breakpoint 1 condition: index out of range\n" + PROMPT)
        s.stopped("8 in run", "breakpoint 2")
        s.reply(":p state.gates[0]", "true\n")
        s.reply(":c")
        s.exit("0\n1\n2\n")


def line_condition_types(binary):
    with Session(binary, '''class Flags:
    gate:int<8> = 0
    label:string? = nil
let flags = Flags {}
def run(view:Flags):
    let negative_zero = -float(command_line_arguments().length)
    breakpoint()
    for(2) i:
        flags.gate = i
        if i: flags.label = "open"
        print view.gate + int(negative_zero)
        print view.label
        if negative_zero: print "negative zero"
run(flags)
''') as s:
        s.stopped("7 in run")
        for number, line, text, path in (
                (1, 11, "        print view.gate + int(negative_zero)", "view.gate"),
                (2, 11, "        print view.gate + int(negative_zero)", "flags.gate"),
                (3, 12, "        print view.label", "flags.label"),
                (4, 13, '        if negative_zero: print "negative zero"', "negative_zero")):
            s.reply(f":break main.lobster:{line} if {path}",
                    line_break_description(number, line, text, path))
        s.reply(":c")
        s.expect_err("debug error: breakpoint 1 condition: borrowed local\n" + PROMPT)
        for line, number in ((13, 4), (11, 2), (12, 3), (13, 4)):
            s.stopped(f"{line} in run", f"breakpoint {number}")
            s.reply(":c")
        s.exit("0\nnil\nnegative zero\n1\nopen\nnegative zero\n")


def line_condition_truth(binary):
    source = '''enum Choice:
    off
    on
class Box:
    x:float
    text:string? = nil
    items:[int]? = nil
    child:Box? = nil
def Callback() -> int
let cb:Callback = fn(): 9
let nums = [0, 1]
let flags = [false, true]
let choices = [off, on]
let floats = [0.0, nan, 1.0e-310]
let box = Box { -0.0 }
let present = Box { 0.0, text: "", items: [], child: box }
breakpoint()
'''
    cases = [
        ("nums[0]", False), ("nums[1]", True),
        ("flags[0]", False), ("flags[1]", True),
        ("choices[0]", False), ("choices[1]", True),
        ("box.text", False), ("present.text", True),
        ("box.items", False), ("present.items", True),
        ("box.child", False), ("present.child", True),
        ("cb", True),
        ("floats[0]", False), ("floats[1]", True), ("floats[2]", True),
        ("box.x", True),  # The source if tests the payload bits, including the sign bit.
    ]
    stop = source.count("\n")
    source += "".join(f'if {path}: print "{path}"\n' for path, _ in cases)
    with Session(binary, source) as s:
        s.stopped(f"{stop} in __top_level_expression")
        for number, (path, _) in enumerate(cases, 1):
            line = stop + number
            s.reply(f":break main.lobster:{line} if {path}",
                    line_break_description(number, line, source.splitlines()[line - 1], path))
        s.reply(":c")
        for number, (_, truth) in enumerate(cases, 1):
            if truth:
                s.stopped(f"{stop + number} in __top_level_expression", f"breakpoint {number}")
                s.reply(":c")
        s.exit("".join(f"{path}\n" for path, truth in cases if truth))


def line_refuse(binary):
    with Session(binary, '''def run():
    breakpoint()
    // This line has no statement.
    let folded = 5
    print folded
run()
''') as s:
        s.stopped("2 in run")
        s.reply(":break missing.lobster:5", "debug error: unknown file missing.lobster\n")
        for line in (3, 4):
            s.reply(f":break main.lobster:{line}", "debug error: line has no statement\n")
        s.reply(":break main.lobster:5 if nums[not_an_index]",
                "debug error: breakpoint condition: expected an integer index\n")
        s.reply(":break main.lobster:5 if folded + 1", "debug error: breakpoint condition: invalid path\n")
        s.reply(":break main.lobster:5", line_break_description(1, 5, "    print folded"))
        s.reply(":clear 2", "debug error: unknown breakpoint number\n")
        s.reply(":clear 1")
        s.reply(":breaks", "debug: no breakpoints\n")
        s.reply(":break main.lobster:5", line_break_description(2, 5, "    print folded"))
        s.reply(":clear all")
        s.reply(":c")
        s.exit("5\n")


def line_step(binary):
    with Session(binary, '''def first() -> int:
    return 1
def second() -> int:
    return 2
def run():
    breakpoint()
    print first() + second()
    print first() + second()
    print first() + second()
    print "done"
run()
''') as s:
        s.stopped("6 in run")
        s.reply(":step")
        s.stopped("7 in run", "step")
        s.reply(":next")
        s.stopped("8 in run", "step")
        s.reply(":step")
        s.stopped("2 in first", "step")
        # The second callee has the same depth, but is not the frame where :next began.
        s.reply(":next")
        s.stopped("9 in run", "step")
        s.reply(":step")
        s.stopped("2 in first", "step")
        s.reply(":finish")
        s.stopped("10 in run", "step")
        s.reply(":c")
        s.exit("3\n3\n3\ndone\n")


def line_pause(binary):
    with Session(binary, '''def run():
    while not exists_file("done"):
        hot_reload()
        pass()
run()
''') as s:
        s.reply(":pause", "debug: pause requested\n")
        s.stopped("4 in run", "pause")
        s.reply(":next")
        s.stopped("2 in run", "step")
        Path("done").touch()
        s.reply(":c")
        s.exit("")

    with Session(binary, '''def run():
    breakpoint()
    hot_reload()
run()
''') as s:
        s.stopped("2 in run")
        replace_source('def run(): print "reloaded"\nrun()\n')
        s.reply(":reload", "debug: reload requested\n")
        # The poll arms the pause in the last old statement, just before the leave.
        s.send(":c", ":pause")
        s.expect_err(PROMPT + "debug: pause requested\n" + PROMPT + RELOADED)
        s.stopped("2 in __top_level_expression", "pause")
        s.reply(":c")
        s.exit("reloaded\n")


def line_same_line(binary):
    with Session(binary, '''def run():
    var count = 0
    breakpoint()
    while count < 2: count++
    for(3) i: if i >= 0: print i
run()
''') as s:
        s.stopped("3 in run")
        s.reply(":break main.lobster:4", line_break_description(1, 4, "    while count < 2: count++"))
        s.reply(":break main.lobster:5", line_break_description(2, 5, "    for(3) i: if i >= 0: print i"))
        s.reply(":c")
        for count in range(3):
            s.stopped("4 in run", "breakpoint 1")
            s.reply(":p count", f"{count}\n")
            s.reply(":c")
        for _ in range(3):
            s.stopped("5 in run", "breakpoint 2")
            s.reply(":c")
        s.exit("0\n1\n2\n")


def line_arm_midline(binary):
    with Session(binary, '''def before(n:int) -> bool:
    if n == 0: breakpoint()
    return true
def run():
    for(2) i:
        if before(i): print i
run()
''') as s:
        s.stopped("2 in before")
        s.reply(":break main.lobster:6", line_break_description(1, 6, "        if before(i): print i"))
        s.reply(":c")
        s.stopped("6 in run", "breakpoint 1")
        s.reply(":p i", "1\n")
        s.reply(":c")
        s.exit("0\n1\n")


def line_reload(binary):
    source = '''def hit():
    print "old first"
    print "old second"
def run():
    breakpoint()
    hit()
    while not exists_file("done"):
        if hot_reload(): return
run()
'''
    with Session(binary, source) as s:
        s.stopped("5 in run")
        old = line_break_description(1, 3, '    print "old second"')
        new = line_break_description(1, 3, '    print "new first"')
        s.reply(":break ./main.lobster:3", old)
        s.reply(":c")
        s.stopped("3 in hit", "breakpoint 1")
        replace_source(source.replace('    print "old first"', '\n    print "new first"')
                             .replace('    breakpoint()\n', ''))
        s.send(":reload")
        s.expect_err(QUEUED)
        s.reply(":breaks", old)
        s.reply(":c")
        s.expect_err(RELOADED)
        s.stopped("3 in hit", "breakpoint 1")
        s.reply(":breaks", new)
        Path("done").touch()
        s.reply(":c")
        s.exit("old first\nold second\nnew first\nold second\n")


def line_restart(binary):
    source = 'print "old startup"\nbreakpoint()\nprint "old target"\n'
    with Session(binary, source) as s:
        s.stopped("2 in __top_level_expression")
        s.reply(":break main.lobster:3", line_break_description(1, 3, 'print "old target"'))
        s.reply(":c")
        s.stopped("3 in __top_level_expression", "breakpoint 1")
        replace_source(source.replace("old", "new").replace("breakpoint()", "// no builtin stop"))
        s.send(":restart", ":breaks")
        s.expect_err(PROMPT + f"hot reload: pid {s.process.pid}\n")
        s.stopped("3 in __top_level_expression", "breakpoint 1")
        s.expect_err(line_break_description(1, 3, 'print "new target"') + PROMPT)
        s.reply(":c")
        s.exit("old startup\nnew startup\nnew target\n")


def line_evaluation(binary):
    with Session(binary, '''def run():
    print "ready"
    flush_output()
    while not exists_file("done"):
        if hot_reload(): return
run()
def later():
    print "later"
if command_line_arguments().length: later()
''') as s:
        s.reply(":break main.lobster:6", line_break_description(1, 6, "run()"))
        s.reply(":break main.lobster:8", line_break_description(2, 8, '    print "later"'))
        s.send("later()")
        s.stopped("8 in later", "breakpoint 2")
        s.reply(":bt", "#0 later main.lobster:8\n#1 __top_level_expression main.lobster:6\n")
        s.reply(":c")
        s.stopped("6 in __top_level_expression", "breakpoint 1")
        Path("done").touch()
        s.reply(":c")
        s.exit("ready\nlater\nready\n")


def line_return_if(binary):
    with Session(binary, '''import quaternion
breakpoint()
print quat_from_orthonormal_basis(float3 { 1.0, 0.0, 0.0 },
                                 float3 { 0.0, 1.0, 0.0 }, float3 { 0.0, 0.0, 1.0 })
''') as s:
        s.stopped("2 in __top_level_expression")
        module = Path(binary).parent.parent / "modules/quaternion.lobster"
        s.reply(":break quaternion.lobster:55",
                line_break_description(1, 55, "    return if trace > 0.0:", file=module))
        s.reply(":c")
        s.expect_err("debug: stopped at quaternion.lobster:55 in quat_from_orthonormal_basis "
                     "(breakpoint 1)\n" + PROMPT)
        s.reply(":bt", "#0 quat_from_orthonormal_basis quaternion.lobster:55\n"
                       "#1 __top_level_expression main.lobster:3\n")
        s.reply(":step")
        s.expect_err("debug: stopped at quaternion.lobster:56 in quat_from_orthonormal_basis "
                     "(step)\n" + PROMPT)
        s.reply(":c")
        s.exit("quat{0.0, 0.0, 0.0, 1.0}\n")


def line_multiline(binary):
    source = '''def choose(n:int) -> int:
    return switch n:
        case 2: 4
        default: 8

def called(n:int) -> int:
    return (
        n + 1)

def run(n:int):
    var sum = 0
    let value = (
        called(n))
    sum = (
        value)
    if (
        sum == 2):
        print(
            choose(sum))
    while (
        sum < 3):
        sum++
    for(
        sum) i:
        print i
    print sum
breakpoint()
run(
    1)
'''
    with Session(binary, source) as s:
        s.stopped("27 in __top_level_expression")
        for number, line in enumerate((7, 12, 14, 16, 18, 20, 23), 1):
            s.reply(f":break main.lobster:{line}",
                    line_break_description(number, line, source.splitlines()[line - 1]))
        s.reply(":step")
        s.stopped("28 in __top_level_expression", "step")
        for line, function, number in ((12, "run", 2), (7, "called", 1), (14, "run", 3),
                                       (16, "run", 4), (18, "run", 5)):
            s.reply(":c")
            s.stopped(f"{line} in {function}", f"breakpoint {number}")
        s.reply(":step")
        s.stopped("2 in choose", "step")
        s.reply(":bt", "#0 choose main.lobster:2\n#1 run main.lobster:18\n"
                       "#2 __top_level_expression main.lobster:28\n")
        for line, number in ((20, 6), (20, 6), (23, 7)):
            s.reply(":c")
            s.stopped(f"{line} in run", f"breakpoint {number}")
        s.reply(":c")
        s.exit("4\n0\n1\n2\n3\n")


def line_loop_vars(binary):
    template = '''def run(seed:int):
    breakpoint()
    for([0, 1]){args}:
        var n = seed + 5
        print n
        n += 10
        print {elem}
        print {index}
        seed++
run(2)
'''
    for args, elem, index in ((" i, j", "i", "j"), ("", "_", "_index")):
        source = template.format(args=args, elem=elem, index=index)
        with Session(binary, source) as s:
            s.stopped("2 in run")
            s.reply(":break main.lobster:5 if n",
                    line_break_description(1, 5, "        print n", "n"))
            s.reply(":c")
            s.stopped("5 in run", "breakpoint 1")
            s.reply(":bt", "#0 run main.lobster:5\n#1 __top_level_expression main.lobster:10\n")
            loop_vars = "i = 0\nj = 0\n" if args else ""
            s.reply(":locals", "seed = 2\n" + loop_vars + "n = 7\n")
            s.reply(":set n = 78")
            s.reply(":p n", "78\n")
            s.reply(":step")
            s.stopped("6 in run", "step")
            s.reply(":clear all")
            s.reply(":c")
            s.exit("78\n0\n0\n8\n1\n1\n")


def line_condition_structs(binary):
    with Session(binary, '''struct Pair:
    gate:int
    text:string
let pairs = [Pair { 1, "live" }]
def run():
    let local = pairs[0]
    breakpoint()
    for(2) i:
        print local.gate + i
run()
''') as s:
        s.stopped("7 in run")
        for number, path in enumerate(("local", "pairs[0]"), 1):
            s.reply(f":break main.lobster:9 if {path}",
                    line_break_description(number, 9, "        print local.gate + i", path))
        s.reply(":c")
        for number in (1, 2):
            s.expect_err(f"debug error: breakpoint {number} condition: condition has no truth value\n"
                         + PROMPT)
        s.exit("1\n2\n")


def check_line_reload_step(binary, command):
    with Session(binary, '''def run():
    breakpoint()
    if hot_reload(): return
run()
''') as s:
        s.stopped("2 in run")
        replace_source('def run(): print "reloaded"\nrun()\n')
        s.reply(":reload", "debug: reload requested\n")
        for _ in range(2):
            s.reply(":step")
            s.stopped("3 in run", "step")
        s.reply(command)
        s.expect_err(RELOADED)
        s.stopped("2 in __top_level_expression", "step")
        assert not OUT.read_text()
        s.reply(":c")
        s.exit("reloaded\n")


def line_reload_next(binary):
    check_line_reload_step(binary, ":next")


def line_reload_finish(binary):
    check_line_reload_step(binary, ":finish")


def check_line_evaluation_step(binary, command):
    with Session(binary, '''def probe() -> int:
    return 5
def run():
    while not exists_file("done"):
        if hot_reload(): return
run()
if command_line_arguments().length: print probe()
''') as s:
        s.reply(":break main.lobster:2", line_break_description(1, 2, "    return 5"))
        s.send("probe()")
        s.stopped("2 in probe", "breakpoint 1")
        s.reply(":clear all")
        s.reply(command)
        s.stopped("6 in __top_level_expression", "step")
        assert OUT.read_text() == "5\n"
        Path("done").touch()
        s.reply(":c")
        s.exit("5\n")


def line_evaluation_next(binary):
    check_line_evaluation_step(binary, ":next")


def line_evaluation_finish(binary):
    check_line_evaluation_step(binary, ":finish")


def line_restart_step(binary):
    with Session(binary, '''def run():
    if hot_reload(): return
    breakpoint()
    hot_reload()
run()
''') as s:
        s.stopped("3 in run")
        s.reply(":step")
        s.stopped("4 in run", "step")
        replace_source('print "restarted"\n')
        s.send(":next", ":restart")
        s.expect_err(PROMPT + "debug: pending step or pause cancelled by restart\n" + PROMPT
                     + f"hot reload: pid {s.process.pid}\n")
        s.exit("restarted\n")


def line_no_breaks(binary):
    with Session(binary, '''def run(n:int):
    var count = 0
    for(n) i:
        count += i
    print count
run(1000)
''') as s:
        plain = subprocess.run([binary, str(SOURCE)], capture_output=True, text=True, check=True)
        assert plain.stderr == ""
        s.exit(plain.stdout)


if __name__ == "__main__":
    binary, case = sys.argv[1:]
    if case.startswith("error-"):
        error(binary, case[6:])
    else:
        globals()[case.replace("-", "_")](binary)
