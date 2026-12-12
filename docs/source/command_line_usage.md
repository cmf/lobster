---
title: Using Lobster from the command line
---

Basic usage
-----------

If you have a file `helloworld.lobster` that contains

~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ lobster
print "Hello, World!"
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

then running it like so will compile and run it:

~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ bash
bin/lobster helloworld.lobster
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Command line options
--------------------

Format: `lobster [ OPTIONS ] [ FILE ] [ -- ARGS ]`

-   `FILE` : main Lobster file to compile & run.

-   `-- ARGS` pass args to the running Lobster program, available from
    `command_line_arguments()`. Must be last on the command-line.

-   `--pak` or `--rpak` : generates a pakfile (currently always called "`default.lpak`") in the
    same folder as the `.lobster` file it reads, and doesn't run the program
    afterwards. If you run lobster with no arguments at all, it will try to load
    "`default.lpak`" from the same folder it resides in. Only `--rpak` includes
    runnable code in the pak, useful with jit mode runs, whereas without is useful with
    executables build with `--cpp`.
    Distributing programs created in lobster can be as simple as packaging up the lobster
    executable with a runnable pakfile. The pakfile contains the libtcc C code, and any data
    files you have specified with the `pakfile` keyword, see “Distributing
    Lobster programs” in the [implementation](implementation.html) documentation.

-   `--mir` : by default, Lobster runs your code with the `libtcc` JIT backend,
    which makes for quick startup/iteration but is some 2x slower than the maximally
    fast `--cpp` option. `--mir` uses an optimizing JIT that is slower to start
    up, but is much closer in speed to `--cpp`. Ideal for speed-sensitive applications
    during development.

-   `--hot-reload` : enables live code reload and terminal evaluation for a running program.
    See “Hot reload” below.

-   `--cpp` : compiles to a .cpp file. Please make sure to follow
    [implementation](implementation.html) on how to use this feature.
    Useful if you’ve created something in Lobster that could use a bit more speed,
    for a shipping build. Not recommend to be used during development.

-   `--import RELDIR` specifies a dir relative to FILE from which `import`
    (and `pakfile`) statements can be resolved, or any loading the running
    program does. Does the same as adding `import from "RELDIR"` to the top
    of your program.

-   `--runtime-no-asserts` : Compile with asserts off, don't use unless you know what you're doing.
-   `--runtime-asserts` : Compile with asserts on (default).
-   `--runtime-stack-traces` : Compile with asserts on + line info + function tracking
    for better runtime errors (stack traces) and profiling. Small effect on speed.
-   `--runtime-debug` : Same as verbose, but now tones inlining way down to get
    better stack traces. Larger effect on speed.
-   `--runtime-debug-dump`: Write a memory dump on a Lobster runtime error.
-   `--runtime-debugger`: Stop on errors if a debugger is available. With `--hot-reload`, enable the text debugger.
-   `--runtime-debugger-dump`: Write the dump before the error stop. See “Debugger” below.

-   `--main MAIN` : after compiling FILE, if present, compile this file and
    run it. This is useful when running Lobster from an editor, where you
    may be editing a module that is not the main file, would like to see that it
    compiles by itself, but to run it need to be launching the main Lobster
    program it belongs to (e.g. `main.lobster` in the same folder).

-   `--wait` : makes the compiler wait for commandline input before it exits. Useful
    in Windows batch files.
-   `--noconsole` : Close console window (Windows)

-   `--verbose` : verbose mode, outputs additional stats about the program being
    compiled/run. `--debug` outputs even more, only useful for working on the compiler.
-   `--silent` : Only output errors.

-   `--errors N` : the maximum amount of errors to output, default 10.

-   `--warn-unused` : also warn about functions (each overload), global variables and imports
    of the program's own files (not those found in a `modules/` directory) that nothing in the
    program uses. Unused local variables are always warned about.

-   `--index FILE` : write the program's definitions (functions, variables, types, fields,
    enums) and where each is used to `FILE`, as JSON, for editors. It is written even when
    the program has errors. The format is described in `dev/src/lobster/index.h`.

-   `--full-error` : Lobster is able to generate _compile time stack traces_ when
    the typechecker fails, but those can get long, so by default they get truncated,
    and only shown for the first error.
    Use this option to not truncate them, and also dump additional information on
    free/local variables in the function context.

-   `--gen-builtins-html` : dumps a help file of all builtin functions the
    compiler knows about to `builtin_functions_reference.html`.
    `--gen-builtins-names` dumps a plain text list of functions, useful for
    adding to syntax highlighting files etc.

-   `--parsedump` : dumps internal representations of the program as AST.
    Only useful for compiler development or if you are really curious.

-   `--non-interactive-test [N]` : Quit after running N frames (default 1). Useful for running graphical
    programs as part of a test suite.

-   `--background` : Open the window at the bottom of the z-order and without giving it
    focus. Useful for benchmark or test runs that shouldn't interrupt whoever is using
    the computer.

-   `--query`: Ask the compiler to answer a query about definitions in the program being
    compiled. When is this mode, the compiler does not try to do a full compilation,
    but simply tries to answer the query, including ignoring errors or aborting half-way
    if it has to.
    This option is for use by an IDE or LSP server implementation.
    All further args are passed to the query.
    The first arg is the kind of query (e.g. `definition` or `complete`).
    The second arg is the file this query should take place in (as a relative path, i.e
    `foo/bar.lobster`).
    The 3rd arg is the line where the query should happen.
    The 4th arg is the identifier the query is about.
    The rest of the args depend on the query type, if any.
    For `definition` a response will be the location of the definition.
    For `complete`, it will return a list of possible fields/methods.

Lobster source code may start with a shebang `#!` so you can embed the command-line in
a Lobster script.

Hot reload
----------

Use `bin/lobster --hot-reload main.lobster` during development. This mode needs the
`libtcc` JIT on POSIX. It does not work with `--mir`, `--cpp`, or `--rcstats`.

Keep anything that needs to survive a reload in top-level variables. For example,
initialize the application once, then call the loop from a separate top-level statement:

~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ lobster
let app = init(command_line_arguments())
run(app)
shutdown(app)

def run(app):
    while app.running:
        if hot_reload(): return
        // Run one frame here.
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Call `hot_reload()` between frames. On `true`, return to the top level (use `break`
if the loop is at top level). The session runs the current top-level statement again
from its start. It does not rerun completed statements. Loop locals are new each time.
Without `--hot-reload`, `hot_reload()` always returns `false`.

Saving a file does not request a reload. Type `:reload` and press Enter, or send
`SIGUSR1` to the process id printed at startup. Only send this signal to a program
run with `--hot-reload`. Type `:restart` to start over with fresh state. A compile
error at launch or a runtime error puts the session in waiting mode until a reload
request can compile and start the program. The debugger, if enabled, opens first on
a runtime error. The session reads terminal input only in the foreground.

A successful reload prints `hot reload: reloaded` on stderr. If an edit fails to
compile while the program is running, the session prints `hot reload compile error:`
and the compiler diagnostic. The old code keeps running.

Other input lines are Lobster code. The session evaluates each line once in the main
file, just before the running statement. It prints a result, if any, to standard
output and restores the program's code. Session messages go to standard error.
The running statement must start in the main file. A line can use functions and
read or change existing top-level variables. It cannot see locals or variables
from later statements, define a top-level variable, or span multiple input lines.
A line that only declares something has nothing to evaluate. An evaluation compile
reports warnings only for the typed line.

If an evaluated line calls a function that polls `hot_reload()`, `:restart` still
restarts when read. A pending reload or another line makes `hot_reload()` return
`true` so the function can return. The session handles the pending request after
the current evaluation ends.

A compile error or a refusal before the loop returns leaves the program running
without interruption. If the session finds a function or `typeid` value that was
stored in state after `hot_reload()` returned `true`, it refuses the evaluation
and re-enters the current statement with the old code. The line does not run. If the line runs
but prevents the session from restoring the original code, the session reports
that line numbers are shifted until the next successful reload.

Reload and evaluation refuse changes to completed statements (other than layout
and comments) or to the types of variables those statements defined. You can add
new types and change layouts that live state does not use. Class and struct
layouts used by live state must stay the same, including their ancestors. Classes
with live instances must still appear in the switch and virtual-call tables they
need. Enums used by live state must keep their definitions. Each live object must
match exactly one type in the new program. A type refusal names the type or the
kept variable. If a variable's old and new types depend on inferred lambda types,
reload and evaluation skip the type comparison and can keep only `nil`.
Reload and evaluation also refuse live function or `typeid` values and vectors
of these types (including empty vectors). A `typeid` holds an offset into the old
program's type table. If a `typeof` result becomes a plain `int`, the session
cannot detect it and the offset may become stale. Other causes for refusal are
active nilability promotions at the running statement, duplicate type names in
the same file, `static` or `static_frame` variables, and worker threads.
Restart after major type changes or to rebuild data initialized from changed code.
Each accepted reload keeps the old compiled module in memory because strings can
still refer to it.

Debugger
--------

Start a POSIX JIT session with `bin/lobster --hot-reload --runtime-debugger main.lobster`.
Send one command per line on stdin. The session reads commands while stopped or when
running code calls `hot_reload()`. Use a pipe or keep the terminal job in the foreground.
For an SDL3 host such as lobster-sdl3, set `SDL_VIDEODRIVER=dummy` for headless runs
of games that support that driver. You can also stop from code with `breakpoint()` or
`breakpoint(condition)`.

On a stop, stderr shows the source location, function and reason, then `(debug)`:

```
debug: stopped at main.lobster:9 in leaf (breakpoint())
(debug)
```

At a stop, wait for `(debug)` after each command before sending the next one. After
resuming, wait for the next stop before inspecting state again. `:reload` and `:restart`
while running use the hot-reload status messages. Keep the pipe open: closing it releases
the stop. Program output stays on stdout.

| Command | When | Action |
|---|---|---|
| `:break FILE:LINE [if PATH]` | Running or stopped | Set a breakpoint on a compiled statement line. Prints its number and source text. |
| `:breaks` | Running or stopped | List breakpoints and their current source text. |
| `:clear N` or `:clear all` | Running or stopped | Remove one breakpoint by number, or all breakpoints. |
| `:pause` | Running | Stop at the next statement after the session reads the command. |
| `:bt` | Stopped | List frames as `#N function file:line`, newest first. |
| `:frame N` | Stopped | Select a frame for `:locals`, `:p` and `:set`. Each stop starts at frame `0`. |
| `:locals` | Stopped | List available locals and parameters in the selected frame. |
| `:p PATH` | Stopped | Print a value with Lobster's print settings. |
| `:set PATH = VALUE` | Stopped | Write a matching scalar int, finite float, or enum value (name or number, including bool). |
| `:c` | Stopped | Resume, or acknowledge an error. |
| `:step` | Stopped | Run to the next statement, including in a callee. |
| `:next` | Stopped | Run to the next statement in the current call or a caller. |
| `:finish` | Stopped | Run to the next statement in a caller. |
| `:quit` | Stopped | End the program. |
| `:reload` | Running or stopped | Request a reload. At a stop, it replies `debug: reload requested` without resuming. |
| `:restart` | Running or stopped | Restart immediately with fresh program state. |

Use a unique file name or path suffix for `:break`. For a multiline statement, use
its first line. A condition uses the Lobster `if` truth test in the frame that hits
the breakpoint. `:frame N` does not change that frame. A condition in `:break` takes
only a path, not an expression. For a comparison, put `breakpoint(app.frame == 5)` in
code. If the path cannot be read or names a struct, the debugger reports the condition error
once and skips that breakpoint.

After `:reload`, resume and let `hot_reload()` return `true`. Only after the old frames
unwind can the session apply the reload. Breakpoints keep their file and line across
reload and restart. Check `:breaks` after edits that move lines. `:next` and `:finish`
can stop at the first statement after a reload if the old frames unwind first.
A restart does not keep a pending step.

An error stop gives the reason `error: MESSAGE`. You can inspect the frames but cannot
step past the error. `:c` acknowledges it: the VM unwinds, reports the error and restarts
in waiting mode. Send `:reload` after a fix, or queue it before `:c` if it is already saved.
Use `:quit` to end the session instead. Worker threads do not stop in a text session.

### Reading and changing values

A path starts at a name visible in the frame. A function frame sees globals declared
before the function in the source, as the code does. Follow fields and vector indices,
for example `app.p.x` or `items[0]`. Paths are not expressions. `:set` does not
change strings, references, structs or packed fields. Refusals begin with `debug error:`.
A line of Lobster code at a stop gets `debug error: not a debugger command`.

- `:locals` shows `<borrowed>` for borrowed reference locals and parameters. A path that
  starts there gives `debug error: borrowed local`. Use `:bt` and `:frame N` to select a
  frame that owns the value. Use `:p` with the owner's name, or read it from its global owner.
- `not available here` means the name cannot be read at this stop. For example, a local
  can be out of scope or optimized away. The debugger does not fall back to a same-named
  global. Select the frame with the live value, or stop where the variable is available.
- A dotted name can collide with a qualified global or give `path is ambiguous with namespace`.
  For a global, select a frame without the collision. For an ambiguous field path, print its
  unambiguous prefix, or use another name or path to the value.

### Window hook for hosts

Register a window with `SetDebuggerWindow` in `dev/src/lobster/debugger.h`. Call `DebugPoll`
from each window frame and return its action when it has one. If the window cannot open,
return no action and the session uses the text loop. Use `DebugGlobalReadable` on the first
slot of a global to check if it is readable. No result means there are no debugger records.
Without `--hot-reload`, there is no text session; an available window can still handle stops.

### Dumps for tester builds

Use `--runtime-debug-dump` to collect Lobster runtime errors without an interactive stop.
Use `--runtime-debugger-dump` to also stop if a debugger is available; the dump comes first.
For a native (`--cpp`) build, pass the level when translating the source, not when running
the executable. The dump does not need a window or an engine build.

Each error writes a separate `crash_stack_trace_memory_dump_*.flex` file (FlexBuffers).
It contains the error and, when recorded, the stack frames and their available locals.
The dump and the error trace at these levels omit out-of-scope locals and show borrowed
reference locals and parameters as `<borrowed>`. These dumps do not catch native crashes.

Look next to the main source file (JIT) or the executable (native). If that folder is not
writable, the runtime tries the working folder, then the system temp folder. It prints the
full path of the dump it writes.

To print the dump as JSON, save this as `read_dump.lobster` and run
`lobster read_dump.lobster -- /full/path/to/dump.flex`:

```lobster
let data = read_file(command_line_arguments()[0], true)
assert data
let json, err = flexbuffers_binary_to_json(data, true, "  ")
assert not err
print json
```

Default directories
-------------------

It's useful to understand the directories lobster uses, both for reading source
code files and any data files the program may use:

-   the root repo directory: This is the main folder that has the default
    `bin modules data docs samples tests` folders inside of it.

-   the auxiliary directory: this is where the main `.lobster` file being
    compiled resides.

-   the directory for writing files: the same as auxiliary on desktop platforms,
    but often a special directory on mobile platforms.

-   On Linux additionally it can load files from `/usr/share/lobster/` (or
    whatever path was configured for install by CMake, see `DATADIR`) if
    the above paths don't work. This is to allow package managers to install
    Lobster in the system directories.

Additionally, if any of these folders contains a `modules` directory, it will
load source code from there as well.

Any of the Lobster builtin commands that load data files specify paths relative
to either the main or auxiliary directories (and either / or \\ may be used as
path separators). If you package up a Lobster program for distribution, all
these files can be packed into a pakfile, see `--pak`.

Output
------

Running lobster may result in a compiler error, that generally look something
like this:

~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
mygame.lobster(960): error: unknown identifier: highscor
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

If compiled correctly, running will give you output from your own print
statements, and additionally at some point may cause a runtime error, which can
look something like this:

~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
pythtree.lobster(15): VM error: division by zero
in block -> pythtree.lobster(16)
   i = 0
in block -> pythtree.lobster(16)
in function: branch -> pythtree.lobster(29)
   poly = [[1.000000, 0.000000, 0.000000, 0.000000]:xyzw, [-1.000000, ...]:xyzw, ....]
   len = 4
   scale = 0.700000
   max = 11.000000
   n = 0
in block -> pythtree.lobster(29)
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

This is called a stack trace. Besides the error and the line it happened on, it
will show all functions and blocks that called that code, in reverse order, with
any local variables and their values. This helps you get an idea where the
problem came from and helps in debugging.
