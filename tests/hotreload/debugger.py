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
            assert self.process.poll() is None, f"exit before {description}"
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
        s.reply(":locals", 'p = Pair{9, 2.5}\ntext = "hi\\nthere"\nobj = Outer{[..]}\n')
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
        s.process.stdin.close()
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
        s.reply(":locals", "v = [Box{1}, nil]\ni = 0\none = Box{1}\n")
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
        s.reply(":locals", "top = Box{5}\n")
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
        s.reply(":locals", "v = [Box{1}, Box{2}]\nk = 3\ntwo = Box{2}\ne = Box{1}\ni = 0\n")
        s.reply(":c")
        s.stopped("12 in run")
        s.reply(":c")
        s.stopped("19 in run")
        s.reply(":locals", "v = [Box{1}, Box{2}]\nk = 3\ntwo = Box{2}\na = 3\nb = 4\n")
        s.reply(":c")
        s.stopped("25 in function4")
        s.reply(":locals", "x = 1\n")
        s.reply(":c")
        s.stopped("27 in run")
        s.reply(":locals", "v = [Box{1}, Box{2}]\nk = 3\ntwo = Box{2}\na = 3\nb = 4\n"
                            "three = Box{1}\n")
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
        s.reply(":locals", "a = []\nh = Holder{[]}\n")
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


if __name__ == "__main__":
    binary, case = sys.argv[1:]
    if case.startswith("error-"):
        error(binary, case[6:])
    else:
        globals()[case.replace("-", "_")](binary)
