#!/bin/sh
set -eu

bin=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
testdir=$(cd "$(dirname "$0")" && pwd)
cases=$testdir/cases
tmp=$(mktemp -d "${TMPDIR:-/tmp}/lobster-hotreload.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT TERM

launch() {
    "$@" <"${input:-/dev/null}" >"$output" 2>"$output.err" &
    pid=$!
    echo "$pid" >"$output.pid"
    (
        sleep 10 &
        timer=$!
        trap 'kill "$timer" 2>/dev/null; exit 0' TERM
        wait "$timer"
        kill -KILL "$pid" 2>/dev/null && echo 'TIMEOUT' >>"$output.err"
    ) &
    watchdog=$!
}

finish() {
    status=0
    wait "$pid" || status=$?
    kill "$watchdog" 2>/dev/null || :
    wait "$watchdog" || :
    return "$status"
}

run_case() (
    case_name=$1
    output=$2
    mode=$3
    shift 3
    dir=$(mktemp -d "$tmp/case.XXXXXX") || exit 1
    cp "$cases/$case_name.lobster" "$dir/" || exit 1
    cd "$dir" || exit 1
    set -- "$case_name.lobster" -- "$@"
    case "$mode" in
        hot) set -- --hot-reload "$@" ;;
        debug) set -- --runtime-debugger "$@" ;;
        hot-debug) set -- --hot-reload --runtime-debugger "$@" ;;
        hot-rcstats) set -- --hot-reload --rcstats "$@" ;;
        rcstats-hot) set -- --rcstats --hot-reload "$@" ;;
    esac
    launch "$bin" "$@"
    finish
)

clean() {
    ! grep -Eq 'LEAKS FOUND|STRING CONSTANT REFERENCE COUNTS OFF|TIMEOUT' "$@"
}

session_pid() {
    grep -Fxq "hot reload: pid $(head -1 "$1.pid")" "$1.err"
}

state_test() {
    plain=0 hot=0
    run_case state "$tmp/plain" plain || plain=$?
    run_case state "$tmp/hot" hot || hot=$?
    [ "$plain" -eq 7 ] && [ "$hot" -eq 7 ] &&
        cmp "$tmp/plain" "$tmp/hot" && session_pid "$tmp/hot" &&
        grep -Fxq 'total: 17, 10' "$tmp/hot" &&
        grep -Fxq 'early return' "$tmp/hot" &&
        ! grep -Fq 'last statement' "$tmp/hot" &&
        clean "$tmp/plain" "$tmp/plain.err" "$tmp/hot" "$tmp/hot.err" || return 1

    plain=0 hot=0
    run_case state "$tmp/plain-final" plain final || plain=$?
    run_case state "$tmp/hot-final" hot final || hot=$?
    [ "$plain" -eq 7 ] && [ "$hot" -eq 7 ] &&
        cmp "$tmp/plain-final" "$tmp/hot-final" && session_pid "$tmp/hot-final" &&
        grep -Fxq 'total: 17, 10' "$tmp/hot-final" &&
        grep -Fxq 'last statement' "$tmp/hot-final" &&
        ! grep -Fq 'early return' "$tmp/hot-final" &&
        clean "$tmp/plain-final" "$tmp/plain-final.err" "$tmp/hot-final" "$tmp/hot-final.err"
}

builtin_test() {
    run_case builtin "$tmp/builtin" plain && run_case builtin "$tmp/builtin-hot" hot &&
        cmp "$tmp/builtin" "$tmp/builtin-hot" && session_pid "$tmp/builtin-hot" &&
        grep -Fxq 'hot_reload is false' "$tmp/builtin" &&
        clean "$tmp/builtin" "$tmp/builtin.err" "$tmp/builtin-hot" "$tmp/builtin-hot.err" ||
        return 1

    run_case reference_count "$tmp/count" plain && grep -Fxq 'extra references: 0' "$tmp/count" ||
        return 1
    (
        dir=$(mktemp -d "$tmp/case.XXXXXX") && cd "$dir" &&
            cp "$cases/reference_count.lobster" . || exit 1
        output="$tmp/count-hot"
        launch "$bin" --hot-reload reference_count.lobster
        trap 'kill -TERM "$pid" 2>/dev/null || :; finish 2>/dev/null || :' EXIT
        wait_line "$output.err" 'hot reload: waiting for a reload request' &&
            session_pid "$output" &&
            grep -Fq 'cannot preserve reference_count() with top-level borrows' "$output.err" &&
            [ ! -s "$output" ] && clean "$tmp/count" "$tmp/count.err" "$output" "$output.err"
    ) || return 1

    rejected=0
    for mode in hot-rcstats rcstats-hot; do
        status=0
        run_case builtin "$tmp/$mode" "$mode" || status=$?
        if [ "$status" -eq 1 ] &&
            grep -Eq -- '^--hot-reload .*cannot be used with .*--rcstats' "$tmp/$mode" &&
            ! grep -Fq 'hot_reload is false' "$tmp/$mode"; then
            rejected=$((rejected + 1))
        fi
    done
    [ "$rejected" -eq 2 ]
}

breakpoint_test() (
    dir="$tmp/reload-$1"
    mkdir "$dir" || exit 1
    case "$1" in
        debug-always) stop='debug: stopped at breakpoint.lobster:4 in run (breakpoint())' ;;
        debug-true) stop='debug: stopped at breakpoint.lobster:5 in run (breakpoint(cond))' ;;
        debug-false) stop='' ;;
        debug-frame) stop='debug: stopped at breakpoint.lobster:1 in helper (breakpoint())' ;;
    esac
    for mode in plain hot debug hot-debug; do
        out="$dir/out.$mode"
        run_case breakpoint "$out" "$mode" "$1" &&
            printf '%s\n' continued | cmp - "$out" || exit 1
        {
            case "$mode" in
                hot|hot-debug) printf 'hot reload: pid %s\n' "$(head -1 "$out.pid")" ;;
            esac
            if [ "$mode" = hot-debug ] && [ -n "$stop" ]; then
                printf '%s\n' "$stop" '(debug)'
            fi
        } | cmp - "$out.err" || exit 1
    done
)

# Engine binaries register a window hook, but these programs never open a main window.
engine_debugger_test() (
    dir="$tmp/reload-$1"
    mkdir "$dir" && cd "$dir" || exit 1
    output="$dir/out"
    case "$1" in
        engine-no-dump|engine-dump)
            level=debugger
            [ "$1" != engine-dump ] || level=debugger-dump
            printf '%s\n' 'assert command_line_arguments().length' > main.lobster
            launch "$bin" "--runtime-$level" main.lobster
            status=0
            finish || status=$?
            [ "$status" -eq 1 ] && grep -Fq 'assertion failed:' "$output" || exit 1
            set -- crash_stack_trace_memory_dump_*.flex
            if [ "$level" = debugger-dump ]; then
                [ "$#" -eq 1 ] && [ -s "$1" ]
            else
                [ ! -e "$1" ]
            fi ;;
        engine-manual-name|engine-manual-records)
            python3 -I "$testdir/dump.py" "$bin" --case "${1#engine-}" ;;
        engine-worker-always|engine-worker-true)
            case "$1" in
                engine-worker-always) call='breakpoint()' ;;
                engine-worker-true) call='breakpoint(true)' ;;
            esac
            cat > main.lobster <<EOF
if is_worker_thread():
    $call
    print "worker continued"
else:
    start_worker_threads(1)
    stop_worker_threads()
    print "main finished"
EOF
            launch "$bin" main.lobster
            finish && grep -Fxq 'main finished' "$output" &&
                grep -Fq 'worker error: VM error (main.lobster): breakpoint: no main window for imgui' "$output" &&
                ! grep -Fq 'worker continued' "$output" || exit 1
            output="$dir/out.hot"
            launch "$bin" --hot-reload --runtime-debugger main.lobster
            finish && printf '%s\n' 'worker continued' 'main finished' | cmp - "$output" &&
                printf 'hot reload: pid %s\n' "$pid" | cmp - "$output.err" ;;
    esac
)

wait_line() {
    while ! grep -Fq -- "$2" "$1"; do
        kill -0 "$pid" 2>/dev/null || return 1
        sleep 0.02
    done
}

change() {
    # Literal substitution, including embedded newlines.
    edit_file=${3:-main.lobster}
    FROM=$1 TO=$2 perl -0pe 's/\Q$ENV{FROM}\E/$ENV{TO}/ or die "pattern not found\n"' \
        "$edit_file" > main.next && mv main.next "$edit_file"
}

add_type() {
    change 'def warmup():' "class Added$1:
    x:int

def warmup():
    let extra$1 = Added$1 { 1 }
    assert extra$1.x == 1"
}

reload_test() (
    n=$1
    dir="$tmp/reload-$n"
    mkdir "$dir" && cd "$dir" || exit 1
    output="$dir/out"
    expected=1
    reason=
    result=new
    case "$n" in
        1|9|13) result='new 42' ;;
        10) result='new Child{42} child true base false' ;;
        16) result='new [a_member] [b_member]' ;;
        19) result='new 2 7' ;;
        21) result='new 42 2.5 abc (3, 4)' ;;
        64) result='new value 42' ;;
        67) result='new Tree{[Tree{[]}]}' ;;
        68) result='new Handles{[], []}' ;;
        71) result='new []' ;;
        73) result='old Holder{Snack{apple}}' ;;
        74) result='new nil' ;;
        75|76) result='old true feline' ;;
        77|78) result='new true feline feline' ;;
        80) result='old apple' ;;
        81) result='old [[Point{1, 2}]]' ;;
        82) result='old [apple]' ;;
        83) result='old []' ;;
        84|86) result='old true' ;;
        85|89) result='old TagF{9, nil} true' ;;
        87) result='new true false' ;;
        90|91) result='old Tag{9}' ;;
        92) result='old holder' ;;
        93) result='old type id' ;;
        94|95) result='new nil 7' ;;
        96) result='old Tag{9}' ;;
        97) result='old []' ;;
        98) result='old Tag{0}' ;;
        100) result='old nil' ;;
        101|102) result='old true' ;;
        103) result='old 0' ;;
        104) result='new 42 true' ;;
        105) result='old 99' ;;
        106) result='new 0' ;;
        107|111) result='new 99' ;;
        108|109|110) result='old true' ;;
        112|113) result='new 17' ;;
        114|116) result='old 17' ;;
    esac
    fixture=$n
    case "$n" in
        30) fixture=29 ;;
        32|33) fixture=31 ;;
        35) fixture=34 ;;
        37) fixture=36 ;;
        61) fixture=60 ;;
        76|77|78) fixture=75 ;;
        86|87) fixture=84 ;;
        89) fixture=85 ;;
        95|96|97|98|100) fixture=94 ;;
        106|108) fixture=105 ;;
        109) fixture=107 ;;
        114|116) fixture=112 ;;
    esac
    if [ -f "$cases/$fixture.lobster" ]; then
        cp "$cases/$fixture.lobster" main.lobster || exit 1
    else
        printf '%s\n' 'def version(): return "old"' > main.lobster
    fi
    case "$n" in
        5) printf '%s\n' 'print "first"' | tee first.lobster > second.lobster ;;
        16) for i in a b; do
                printf 'private enum E:\n    %s_member\ndef %s_values(): return [%s_member]\n' \
                    "$i" "$i" "$i" > "$i.lobster"
            done ;;
    esac
    case "$n" in
        9|13|28|34|35) ;;
        *) cp "$cases/loop.inc" loop.lobster && printf '\nimport "loop.lobster"\nrun()\n' \
            >> main.lobster || exit 1 ;;
    esac
    case "$n" in
        30) change 'var pick' 'nonlocal var pick' || exit 1 ;;
        33) change 'nonlocal var item:P = ' 'var item:P = ' || exit 1 ;;
        61) change 'let keep = Item { 42 }
print keep' '' || exit 1 ;;
        75) change ' {pet.label()}' '' || exit 1 ;;
        76) change ' {identify(pet)}' '' || exit 1 ;;
        77) change 'Cat<T>' Cat && change 'Cat<int>' Cat &&
            change 'data:T' 'data:int' || exit 1 ;;
        86) change 'Tag<F>' 'Tag<[F]>' && change 'Tag<F>' 'Tag<[F]>' || exit 1 ;;
        95) change '-> Tag<T>?' '-> [Tag<T>]?' || exit 1 ;;
        96) change 'return nil' 'return Tag<T> {}' || exit 1 ;;
        97) change '-> Tag<T>?: return nil' '-> [Tag<T>]?: return []' || exit 1 ;;
        98) change 'class Tag<T>' 'struct Tag<T>' && change 'n = 9' 'n = 0' &&
            change '-> Tag<T>?: return nil' '-> Tag<T>: return Tag<T> {}' || exit 1 ;;
        106) change '[Number { 99 }]' '[]' && change 'keep[0].n' 'length(keep)' || exit 1 ;;
        108) change 'keep:[Number] = [Number { 99 }]' 'keep:[Choice] = [Number { 99 }]::Choice' &&
            change 'keep[0].n' 'keep[0] is Number' || exit 1 ;;
        109) change 'choice:Number' 'choice:Choice' &&
            change 'keep[0].choice.n' 'keep[0].choice is Number' || exit 1 ;;
        112|116) printf '%s\n' 'let stamp:Stamp = Stamp {}' 'print read_stamp() == typeof string' >> main.lobster ;;
        113) printf '%s\n' 'let id:typeid = make_id()' 'print id == typeof string' >> main.lobster ;;
        114) change 'run()' 'let stamp:Stamp = Stamp {}
run()' || exit 1 ;;
    esac
    set -- "$bin" --hot-reload main.lobster
    case "$n" in
        38) launch sh -c 'trap "" USR1; exec "$@"' sh "$@" ;;
        39) launch perl -e '$SIG{USR1} = "IGNORE"; exec @ARGV or die "$!\n"' -- "$@" ;;
        *) launch "$@" ;;
    esac
    if ! wait_line "$output" ready; then finish || :; exit 1; fi
    trap 'kill -KILL "$pid" 2>/dev/null || :; finish || :' EXIT
    case "$n" in
        2) reason='hot reload compile error:'; result=old
           printf '\nvar broken =\n' >> main.lobster ;;
        3) reason='completed statement changed at '; result=old
           change 'print "first"' 'print "changed"' || exit 1 ;;
        4) change 'def apply' 'def unrelated(): return 0

def apply' || exit 1 ;;
        5) reason='completed statement changed at '; result=old
           change 'import "first.lobster"' 'import "second.lobster"
import "first.lobster"' || exit 1 ;;
        6) reason='completed statement changed at '; result=old
           change 'f<int>()' 'f<float>()' || exit 1 ;;
        7) reason='live promotion of p'; result=old ;;
        8) reason='worker threads have started'; result=old ;;
        10) add_type 1 && change 'def version(): return "old"' 'def version():
    print "after id {typeof Child}"
    return "new {obj} {obj.name()} {obj is Child} {base.name()} {base is Child}"' || exit 1 ;;
        11) reason='type changed: P'; result='old 42'
            change '    x:int
    y:int' '    y:int
    x:int' || exit 1 ;;
        12) reason='live vector of functions'; result=old ;;
        14) reason='completed statement changed at '; result=old
            change 'print(P { x: 1 })' 'print(P { y: 1 })
print(P { x: 1 })' || exit 1 ;;
        15) reason='completed statement changed at '; result=old
            change 'x:float' x || exit 1 ;;
        16) change 'import "a.lobster"
import "b.lobster"' 'import "b.lobster"
import "a.lobster"' && change 'return "old"' 'return "new {a} {b}"' || exit 1 ;;
        17) reason='function value in variable item'; result=old ;;
        18) reason='program uses static'; result=old ;;
        19) change '    x:int' '    x:int
    def value(): return 1' || exit 1
            change 'class B : A' 'class B : A
    def value(): return 2' || exit 1
            change 'def version(): return "old"' 'def extra(): return 7
def version(): return "new {object.value()} {extra()}"' || exit 1 ;;
        21) change '    return n + 1' '    let extra = n * 2
    return extra - n + 1' || exit 1 ;;
        22) reason='duplicate type identity: Local'; result=old ;;
        23) reason='enum changed: Fruit'; result=old
            change '    apple
    banana' '    banana
    apple' || exit 1 ;;
        24) reason='type changed: Middle'; result='old 42'
            change 'class Middle:
    x:int' 'class Middle:
    x:int
    y:int = 0' || exit 1 ;;
        26) reason='type changed: Parent'; result='old 42'
            change 'class Parent:' 'abstract class Parent:' || exit 1
            change 'return Parent { 42 }' 'return Child { 42 }' || exit 1 ;;
        27) result=old; expected=0 ;;
        29) reason='completed statement changed at '; result=old
            change 'var pick' 'nonlocal var pick' || exit 1 ;;
        30) reason='completed statement changed at '; result=old
            change 'nonlocal var pick' 'var pick' || exit 1 ;;
        31) reason='completed statement changed at '; result=old
            change 'nonlocal var item:P
' 'var item:P
' || exit 1 ;;
        32) reason='completed statement changed at '; result=old
            change 'nonlocal var item:P = ' 'var item:P = ' || exit 1 ;;
        33) reason='completed statement changed at '; result=old
            change 'var item:P = ' 'var item::P = ' || exit 1 ;;
        34) change '        print "new"' '        print "new"
        count += 1
        print count' || exit 1 ;;
        35) printf '%s\n' 'count += 1' 'print count' >> main.lobster ;;
        36|37) change 'return startup' 'return reload_note' &&
            change 'var startup = "old"' 'var reload_note = "new"' || exit 1
            if [ "$n" -eq 37 ]; then
                reason='completed statement changed at '; result=old
                change 'print "first"' 'print "changed"' || exit 1
            fi ;;
        60|61|71) change '    value:int' '    value:int
    extra:int = 0' || exit 1
            if [ "$n" -eq 60 ]; then reason='type changed: Item'; result=old; fi ;;
        62) reason='type changed: Handle'; result=old
            change 'resource<tcplistener>' 'resource<tcpsocket>' || exit 1 ;;
        63) reason='type changed: Shape'; result=old
            change 'let keep:Shape' 'struct Square : Shape
    side:int
let keep:Shape' || exit 1 ;;
        64|67|68) change 'def version' 'class Added:
    x:int

def version' || exit 1 ;;
        65) reason='type changed: Point'; result=old
            change 'x = 7' 'x = "seven"' || exit 1 ;;
        66) reason='type changed: Point'; result=old
            change '    x:int
    y:int' '    y:int
    x:int' || exit 1 ;;
        69) reason='type changed: C'; result='old 42'
            change 'class B : A' 'class A2 : A
class B : A2' || exit 1 ;;
        70) change '        print text' '        if exists([1, 2], fn(k): k == 1): print "anonymous"
        print text' loop.lobster || exit 1 ;;
        72|73|80|82|83) change '    apple
    banana' '    banana
    apple' || exit 1
            if [ "$n" -ne 72 ]; then reason='enum changed: Fruit'; fi ;;
        74) change '    x:int' '    x:int
    label:string' || exit 1 ;;
        75|76|77) change 'def pick() -> Animal: return cat()' \
                'def pick() -> Animal: return Animal { 5 }' || exit 1
            if [ "$n" -ne 77 ]; then reason='type changed: Cat'; fi ;;
        81) reason='type changed: Point'
            change '    x:int
    y:int' '    y:int
    x:int' || exit 1 ;;
        84|86) reason='type changed: Tag;'
            before=F after=G
            if [ "$n" -eq 86 ]; then before='[F]' after='[G]'; fi
            change "return Tag<$before> {}" 'return Root {}' &&
                change "is Tag<$before>" "is Tag<$after>" || exit 1 ;;
        85) reason='type changed: TagF;'
            change 'class TagF = Tag<F>' 'class TagF = Tag<G>' || exit 1 ;;
        87) change 'return "old {a is Tag<F>}"' 'return "new {a is Tag<F>} {a is Tag<G>}"' || exit 1 ;;
        89) reason='type changed: TagF;'
            change 'class TagF = Tag<F>' 'def F(i:int, j:int) -> int
class TagF = Tag<F>' || exit 1 ;;
        90) reason='type changed: Tag;'
            change 'fn(x:int): x + 1' 'fn(x:string): x + "!"' || exit 1 ;;
        91|92|93)
            case "$n" in
                91) reason='type changed: Tag;' ;;
                92) reason='type changed: Stamp;' ;;
                93) reason='type or definition changed for variable id;' ;;
            esac
            change 'typeof A' 'typeof B' || exit 1 ;;
        96) reason='type changed: Tag?;' ;;
        97) reason='type changed: [Tag]?;' ;;
        98) reason='type changed: Tag;' ;;
        100) reason='type changed: Tag?;'
            change '-> Tag<T>?: return nil' '-> Tag<T>: return Tag<T> {}' || exit 1 ;;
        101) reason='typeid value in variable id;' ;;
        102) reason='typeid value in object of type Holder;' ;;
        103) reason='live vector of typeids: [typeid];' ;;
        104) change 'def version(): return "old {nums[0][0][0]}"' 'def version():
    let ids = [[[typeof int]]]
    return "new {nums[0][0][0]} {ids[0][0][0] == typeof int}"' || exit 1 ;;
        108) reason='live vector of typeids: [Choice];' ;;
        109) reason='live vector of typeids: [Outer];' ;;
        110) reason='live vector of typeids: [Number];' ;;
        114) reason='typeid value in variable stamp;' ;;
        116) reason='access of `stamp` before being initialized'
            change 'return "old 17"' 'return "new {read_stamp() == typeof string}"' || exit 1 ;;
    esac
    case "$n" in
        2|10|16|19|36|37|87|94|95|104|105|116) ;;
        13) add_type 1 && change 'ready 0' 'ready 1' || exit 1 ;;
        *) change 'return "old' 'return "new' || exit 1 ;;
    esac
    case "$n" in
        27) ;;
        28) kill -USR1 "$pid" && kill -USR1 "$pid" || exit 1 ;;
        *) kill -USR1 "$pid" || exit 1 ;;
    esac
    if [ "$n" = 13 ]; then
        wait_line "$output" 'ready 1' && add_type 2 &&
            change 'ready 1' 'ready 2' && kill -USR1 "$pid" &&
        wait_line "$output" 'ready 2' && add_type 3 &&
            change 'ready 2' 'new' && kill -USR1 "$pid" || exit 1
        expected=3
    fi
    case "$n" in
        94|95) wait_line "$output.err" 'hot reload: reloaded' &&
            change 'def version(): return "old {stash}"' 'class Added:
    n = 7
def version(): return "new {stash} {Added {}.n}"' && kill -USR1 "$pid" || exit 1
            expected=2 ;;
    esac
    if [ -n "$reason" ]; then
        wait_line "$output.err" "$reason" && touch done || exit 1
        expected=0
    fi
    finish || exit 1
    trap - EXIT
    session_pid "$output" && clean "$output" "$output.err" &&
        grep -Fxq "$result" "$output" &&
        [ "$(grep -Fxc 'hot reload: reloaded' "$output.err" || :)" -eq "$expected" ] || exit 1
    case "$n" in
        1) [ "$(grep -Fxc 'init' "$output")" -eq 1 ] ;;
        3) grep -Eq 'completed statement changed at .*/main.lobster:1;' "$output.err" &&
           [ "$(grep -Fxc first "$output")" -eq 1 ] && ! grep -Fxq changed "$output" ;;
        4) [ "$(grep -Fxc 42 "$output")" -eq 1 ] ;;
        5) grep -Eq 'completed statement changed at .*/first.lobster:1;' "$output.err" &&
           [ "$(grep -Fxc first "$output")" -eq 1 ] ;;
        10) [ "$(grep '^before id ' "$output" | cut -d' ' -f3)" != \
              "$(grep '^after id ' "$output" | cut -d' ' -f3)" ] ;;
        13) [ "$(grep '^id ' "$output" | sort -u | wc -l)" -eq 4 ] ;;
        24) ! grep -Eq 'type changed: (First|Last)' "$output.err" ;;
        29|30) grep -Eq 'completed statement changed at .*/main.lobster:1;' "$output.err" &&
            if [ "$n" -eq 29 ]; then grep -Fxq '1 110' "$output";
            else grep -Fxq '11 100' "$output"; fi ;;
        31|32|33) line=5; [ "$n" -ne 31 ] || line=4
            grep -Eq "completed statement changed at .*/main.lobster:$line;" "$output.err" &&
                [ "$(grep -Fxc 17 "$output")" -eq 1 ] ;;
        34|35) printf '%s\n' init ready new 41 | cmp - "$output" ;;
        36|37) printf '%s\n' first ready "$result" | cmp - "$output" &&
            [ "$(grep -Fc 'warning: use `let` to declare `startup`' "$output.err" || :)" -eq 1 ] &&
            [ "$(grep -Fc 'warning: use `let` to declare `reload_note`' "$output.err" || :)" -eq 1 ] ;;
        60|62|63|65|66|69|73|75|76|80|81|82|83|84|85|86|89|90|91|92|93|96|97|98|100|101|102|103|108|109|110|114)
            ! grep -Fq 'hot reload compile error:' "$output.err" &&
            [ "$(grep -Fxc ready "$output")" -eq 1 ] ;;
        70) grep -Fxq anonymous "$output" ;;
        94|95|105) printf '%s\n' ready ready "$result" | cmp - "$output" ;;
        112|113|116) printf '%s\n' ready "$result" true | cmp - "$output" ;;
    esac
)

restart_test() (
    n=$1
    dir="$tmp/reload-$n"
    mkdir "$dir" && cd "$dir" || exit 1
    output="$dir/out"
    waiting='hot reload: waiting for a reload request'
    case "$n" in
        40) cp "$cases/40.lobster" main.lobster &&
            printf '%s\n' ':reload' ':restart' > commands || exit 1
            input=commands ;;
        41|45|debug-error) cp "$cases/41.lobster" main.lobster || exit 1 ;;
        debug-frame-error)
            printf '%s\n' 'def fail_here(): assert false' > main.lobster &&
                cat "$cases/41.lobster" >> main.lobster &&
                change '    assert false' '    fail_here()' || exit 1 ;;
        42|44) printf '%s\n' 'var broken =' > main.lobster || exit 1 ;;
        43) cp "$cases/43.lobster" main.lobster || exit 1 ;;
        46|47) cp "$cases/46.lobster" main.lobster || exit 1 ;;
    esac
    case "$n" in
        43|44|47) mkfifo commands || exit 1; input=commands ;;
    esac
    set -- --hot-reload main.lobster -- original-argument
    case "$n" in
        debug-*) set -- --runtime-debugger "$@" ;;
    esac
    launch "$bin" "$@"
    trap 'kill -KILL "$pid" 2>/dev/null || :; finish || :' EXIT
    case "$n" in
        43|44|47) exec 3>commands ;;
    esac
    case "$n" in
        41|45|debug-error|debug-frame-error)
            wait_line "$output" 'ready 42' || exit 1
            if [ "$n" != 45 ]; then
                wait_line "$output.err" "$waiting" &&
                    printf '%s\n' init 'ready 42' | cmp - "$output" || exit 1
            fi
            if [ "$n" = debug-frame-error ]; then failing='    fail_here()'
            else failing='    assert false'; fi
            change '    state += 1' '    print "fixed {state}"' &&
                change "$failing" '    pass()' && kill -USR1 "$pid" || exit 1 ;;
        42|44)
            wait_line "$output.err" "$waiting" || exit 1
            if [ "$n" -eq 44 ]; then
                printf '%s\n' ':reload' >&3 || exit 1
                while [ "$(grep -Fxc "$waiting" "$output.err" || :)" -lt 2 ]; do
                    kill -0 "$pid" 2>/dev/null || exit 1
                    sleep 0.02
                done
            fi
            [ ! -s "$output" ] && printf '%s\n' 'print "fixed"' > main.next &&
                mv main.next main.lobster && kill -USR1 "$pid" || exit 1 ;;
        43)
            wait_line "$output" 'ready 0' && change 'return 0' 'return 1' &&
                printf '%s\n' ':reload' >&3 && wait_line "$output" 'ready 1' &&
                change 'return 1' 'return 2' && kill -USR1 "$pid" &&
                printf '%s\n' ':reload' >&3 || exit 1 ;;
        46|47)
            wait_line "$output" ready && change 'return true' 'return false' || exit 1
            if [ "$n" -eq 46 ]; then kill -USR1 "$pid" || exit 1
            else printf '%s\n' ':reload' >&3 || exit 1; fi ;;
    esac
    finish || exit 1
    trap - EXIT
    session_pid "$output" && clean "$output" "$output.err" || exit 1
    case "$n" in
        40) printf '%s\n' 'first original-argument' 'second original-argument' | cmp - "$output" &&
            [ "$(grep -Fc 'hot reload: pid ' "$output.err")" -eq 2 ] &&
            [ "$(grep -Fxc "hot reload: pid $pid" "$output.err")" -eq 2 ] &&
            [ "$(grep -Fxc 'hot reload: reloaded' "$output.err")" -eq 1 ] &&
            ! grep -Fq "$waiting" "$output.err" ;;
        41|45|debug-error|debug-frame-error)
            printf '%s\n' init 'ready 42' init 'ready 42' 'fixed 42' | cmp - "$output" &&
            [ "$(grep -Fxc "hot reload: pid $pid" "$output.err")" -eq 2 ] &&
            [ "$(grep -Fxc "$waiting" "$output.err")" -eq 1 ] || exit 1
            case "$n" in
                debug-*)
                    if [ "$n" = debug-frame-error ]; then loc='1 in fail_here'
                    else loc='11 in run'; fi
                    grep -E '^debug: stopped|^\(debug\)$' "$output.err" > "$dir/debug.err"
                    printf '%s\n' \
                        "debug: stopped at main.lobster:$loc (error: assertion failed: false)" \
                        '(debug)' | cmp - "$dir/debug.err" ;;
                *) [ "$(grep -Fc 'assertion failed: false' "$output.err")" -eq 1 ] &&
                    ! grep -Eq '^debug: stopped|^\(debug\)$' "$output.err" ;;
            esac ;;
        42|44) expected=1; [ "$n" -ne 44 ] || expected=2
            printf '%s\n' fixed | cmp - "$output" &&
                [ "$(grep -Fc 'hot reload compile error:' "$output.err")" -eq "$expected" ] &&
                [ "$(grep -Fxc "$waiting" "$output.err")" -eq "$expected" ] ;;
        43) printf '%s\n' 'ready 0' 'ready 1' new | cmp - "$output" &&
            [ "$(grep -Fxc 'hot reload: reloaded' "$output.err")" -eq 2 ] ;;
        46|47) printf '%s\n' ready fixed | cmp - "$output" &&
            [ "$(grep -Fxc "hot reload: pid $pid" "$output.err")" -eq 2 ] &&
            [ "$(grep -Fc 'assertion failed: false' "$output.err")" -eq 1 ] &&
            [ "$(grep -Fxc "$waiting" "$output.err")" -eq 1 ] &&
            ! grep -Fq 'hot reload: reloaded' "$output.err" ;;
    esac
)

evaluation_test() (
    n=$1
    dir="$tmp/reload-$n"
    mkdir "$dir" && cd "$dir" && mkfifo commands || exit 1
    ready='entry old 1'
    case "$n" in
        53|54) cp "$cases/evaluation-poll.lobster" main.lobster || exit 1
            ready='entry old' ;;
        55|56|57) ready='entry 1'
            printf '%s\n' 'def fty() -> int' > main.lobster
            case "$n" in
                55) printf '%s\n' 'let keep:fty = fn(): 17' ;;
                56) printf '%s\n' 'let keep:[fty] = []' ;;
                57) printf '%s\n' 'class Holder:' '    cb:fty' 'def make():' \
                    '    let cb:fty = fn(): 17' '    return Holder { cb }' 'let keep = make()' ;;
            esac >> main.lobster
            cat "$cases/evaluation-frozen.lobster" >> main.lobster || exit 1 ;;
        58) cp "$cases/evaluation.lobster" main.lobster &&
            change 'var count = 1' 'var count = 1
print(count > 0)' || exit 1 ;;
        59) printf '%s\n' 'var note = 3' 'print note' > main.lobster &&
            cat "$cases/evaluation.lobster" >> main.lobster || exit 1 ;;
        79|99) if [ "$n" -eq 79 ]; then
                ready='entry old false other animal'
                cp "$cases/75.lobster" main.lobster &&
                    change 'let pet = pick()' 'var pet:Animal = Animal { 5 }' || exit 1
            else
                ready='entry old nil'
                cp "$cases/94.lobster" main.lobster || exit 1
            fi
            cat >> main.lobster <<'EOF'
def run():
    print "entry {version()}"
    flush_output()
    while not exists_file("done"):
        if hot_reload(): return
run()
EOF
            ;;
        88) ready='entry old Root{9}'
            cp "$cases/88.lobster" main.lobster || exit 1 ;;
        115) ready=ready
            cp "$cases/105.lobster" main.lobster &&
                cp "$cases/loop.inc" loop.lobster &&
                printf '%s\n' 'import "loop.lobster"' 'run()' >> main.lobster || exit 1 ;;
        *) cp "$cases/evaluation.lobster" main.lobster || exit 1 ;;
    esac
    output="$dir/out" input=commands
    launch "$bin" --hot-reload main.lobster
    trap 'kill -KILL "$pid" 2>/dev/null || :; finish || :' EXIT
    exec 3>commands
    wait_line "$output" "$ready" || exit 1
    case "$n" in
        48) printf '%s\n' 'app.value' >&3 && wait_line "$output" '42' || exit 1 ;;
        49) printf '%s\n' 'count += 5' >&3 && wait_line "$output" 'entry old 6' || exit 1 ;;
        50) printf '%s\n' 'unknown_name' '[app]' >&3 &&
            wait_line "$output.err" 'unknown identifier `unknown_name`' &&
            wait_line "$output" '[State' || exit 1 ;;
        51) printf '%s\n' 'var another = 10' 'let constant = 10' 'def unused(): return 7' >&3 &&
            wait_line "$output.err" 'nothing to evaluate' || exit 1 ;;
        52) change 'return "old"' 'return "new"' && printf '%s\n' 'version()' >&3 || exit 1
            while [ "$(grep -Fxc 'entry old 1' "$output")" -lt 2 ]; do
                kill -0 "$pid" 2>/dev/null || exit 1
                sleep 0.02
            done
            printf '%s\n' ':reload' >&3 && wait_line "$output" 'entry new 1' || exit 1 ;;
        53|54) printf '%s\n' 'loop()' >&3 || exit 1
            while [ "$(grep -Fxc 'entry old' "$output" || :)" -lt 2 ]; do
                kill -0 "$pid" 2>/dev/null || exit 1
                sleep 0.02
            done
            change 'return "old"' 'return "new"' || exit 1
            if [ "$n" -eq 53 ]; then
                printf '%s\n' ':restart' >&3 && wait_line "$output" 'entry new' || exit 1
            else
                printf '%s\n' ':reload' 'version()' >&3 && wait_line "$output" 'entry new' || exit 1
                while [ "$(grep -Fxc 'entry new' "$output" || :)" -lt 2 ]; do
                    kill -0 "$pid" 2>/dev/null || exit 1
                    sleep 0.02
                done
            fi ;;
        55|56|57)
            case "$n" in
                55) reason='function value in variable keep' ;;
                56) reason='live vector of functions' ;;
                57) reason='function value in object of type Holder' ;;
            esac
            printf '%s\n' '42' ':reload' >&3 || exit 1
            while [ "$(grep -Fc "$reason" "$output.err" || :)" -lt 2 ]; do
                kill -0 "$pid" 2>/dev/null || exit 1
                sleep 0.02
            done ;;
        58) printf '%s\n' '40 + 2 // score' 'count > 0 // check' 'count += 5 // edit' \
                '40 /* block */ + 3' '"a//b"' 'unknown_name' >&3 &&
            wait_line "$output.err" 'unknown identifier `unknown_name`' || exit 1 ;;
        59) printf '%s\n' '40 + 2' '7' '9' 'assert true' >&3 &&
            wait_line "$output.err" 'assert will always succeed with constant value:' || exit 1 ;;
        79) printf '%s\n' 'pet = cat()' >&3 &&
            wait_line "$output" 'entry old true feline feline' || exit 1 ;;
        88) printf '%s\n' 'a = Tag<F> {}' >&3 && wait_line "$output" 'entry old Tag{9}' &&
            change 'return "old {a}"' 'return "new {a is Tag<G>}"' &&
            printf '%s\n' ':reload' >&3 &&
            wait_line "$output.err" 'hot reload refused: type changed: Tag;' || exit 1 ;;
        99|115)
            if [ "$n" -eq 99 ]; then printf '%s\n' 'stash' >&3 || exit 1
            else printf '%s\n' 'keep[0].n' >&3 || exit 1; fi
            while [ "$(grep -Fxc "$ready" "$output")" -lt 2 ]; do
                ! grep -Eq 'hot reload (refused|evaluation):' "$output.err" &&
                    kill -0 "$pid" 2>/dev/null || exit 1
                sleep 0.02
            done ;;
    esac
    touch done || exit 1
    if [ "$n" -eq 52 ]; then
        wait_line "$output.err" 'hot reload: waiting for a reload request' || exit 1
        line=$(grep -n '^assert version' main.lobster | cut -d: -f1)
        grep -Fq "VM error (main.lobster:$line): assertion failed:" "$output.err" &&
            change 'assert version() == "old"' 'pass()' && kill -USR1 "$pid" || exit 1
    fi
    finish || exit 1
    trap - EXIT
    session_pid "$output" && clean "$output" "$output.err" || exit 1
    case "$n" in
        48) printf '%s\n' 'entry old 1' 42 'entry old 1' 'end 1' | cmp - "$output" ;;
        49) printf '%s\n' 'entry old 1' 6 'entry old 6' 'end 6' | cmp - "$output" ;;
        50) printf '%s\n' 'entry old 1' '[State{42}]' 'entry old 1' 'end 1' |
                cmp - "$output" &&
            printf '%s\n' 'print "NOT RUN"' > leave.commands || exit 1
            input="$dir/leave.commands"
            run_case evaluation-leave-refusal "$dir/out.leave" hot &&
                printf '%s\n' 'entry 1' 'entry 2' | cmp - "$dir/out.leave" &&
                grep -Fq 'hot reload refused: live vector of functions' "$dir/out.leave.err" &&
                clean "$dir/out.leave" "$dir/out.leave.err" ;;
        51) printf '%s\n' 'entry old 1' 'end 1' | cmp - "$output" &&
            [ "$(grep -Fc 'cannot define a top-level variable' "$output.err")" -eq 2 ] ;;
        52) printf '%s\n' 'entry old 1' old 'entry old 1' 'entry new 1' 'end 1' \
                'entry new 1' 'end 1' | cmp - "$output" &&
            [ "$(grep -Fxc 'hot reload: reloaded' "$output.err")" -eq 1 ] ;;
        53) printf '%s\n' 'entry old' 'entry old' 'entry new' | cmp - "$output" &&
            [ "$(grep -Fxc "hot reload: pid $pid" "$output.err")" -eq 2 ] ;;
        54) printf '%s\n' 'entry old' 'entry old' 'entry old' 'entry new' new 'entry new' |
                cmp - "$output" &&
            [ "$(grep -Fxc 'hot reload: reloaded' "$output.err")" -eq 1 ] ;;
        55|56|57) [ "$(grep -Fc 'entry ' "$output")" -eq 1 ] &&
            grep -Fxq 'end 1' "$output" && ! grep -Fxq 42 "$output" ;;
        58) printf '%s\n' true 'entry old 1' 42 'entry old 1' true 'entry old 1' 6 \
                'entry old 6' 43 'entry old 6' 'a//b' 'entry old 6' 'end 6' | cmp - "$output" &&
            line=$(grep -n '^run(' main.lobster | cut -d: -f1) &&
            grep -Fq "main.lobster($line): error: unknown identifier \`unknown_name\`" \
                "$output.err" ;;
        59) [ "$(grep -Fc 'warning: use `let` to declare `note`' "$output.err")" -eq 1 ] &&
            [ "$(grep -Fc 'warning: assert will always succeed with constant value:' "$output.err")" -eq 1 ] &&
            grep -Fxq 42 "$output" && grep -Fxq 7 "$output" && grep -Fxq 9 "$output" ;;
        79) printf '%s\n' "$ready" 'Cat{5, 7}' 'entry old true feline feline' | cmp - "$output" &&
            grep -Fq 'cannot restore program after evaluation: type changed: Cat;' "$output.err" ;;
        88) printf '%s\n' "$ready" 'Tag{9}' 'entry old Tag{9}' | cmp - "$output" &&
            grep -Fq 'cannot restore program after evaluation: type changed: Tag;' "$output.err" &&
            ! grep -Fq 'hot reload: reloaded' "$output.err" ;;
        99) printf '%s\n' "$ready" nil "$ready" | cmp - "$output" &&
            ! grep -Fq 'cannot restore program after evaluation' "$output.err" ;;
        115) printf '%s\n' ready 99 ready 'old 99' | cmp - "$output" &&
            ! grep -Fq 'cannot restore program after evaluation' "$output.err" ;;
    esac
)

vector_storage_test() (
    n=$1
    dir="$tmp/reload-$n"
    mkdir "$dir" && cd "$dir" || exit 1
    output="$dir/out" input=commands
    message='hot reload: reloaded'
    command=:reload
    result=0
    case "$n" in
        117|121) rows='let rows:[[Stamp]] = []' ;;
        118) rows='let rows:[[[Stamp]]] = []' ;;
        119) rows='let rows:[[Stamp]?] = [nil]'; result=1 ;;
        120) rows='let rows:[[Stamp]] = [[Stamp {}]]'; result=1
            message='hot reload refused: live vector of typeids: [Stamp]; restart the program to apply changes' ;;
        122) rows='let rows:[[fty]] = []'
            message='hot reload refused: live vector of functions: [[function]]; restart the program to apply changes' ;;
        123) rows='let rows:[[typeid]] = []' ;;
    esac
    if [ "$n" -eq 121 ]; then
        command=rows.length
        message=
        result='0
0'
    fi
    case "$n" in
        122) printf '%s\n' 'def fty() -> int' ;;
        123) ;;
        *) printf '%s\n' 'struct Stamp:' '    id = typeof string' ;;
    esac > main.lobster
    printf '%s\n' "$rows" 'while not hot_reload(): break' 'print rows.length' >> main.lobster &&
        printf '%s\n' "$command" > commands || exit 1
    launch "$bin" --hot-reload main.lobster
    finish && clean "$output" "$output.err" &&
        printf '%s\n' "$result" | cmp - "$output" || exit 1
    {
        printf 'hot reload: pid %s\n' "$pid"
        if [ -n "$message" ]; then printf '%s\n' "$message"; fi
    } | cmp - "$output.err"
)

terminal_test() (
    dir="$tmp/reload-$1"
    mkdir "$dir" && cd "$dir" || exit 1
    python3 -I "$testdir/terminal.py" "$bin" "$1" && clean out out.err
)

debugger_test() (
    dir="$tmp/reload-$1"
    mkdir "$dir" && cd "$dir" || exit 1
    python3 -I "$testdir/debugger.py" "$bin" "${1#dbg-}" && clean out out.err
)

terminal_tests= debugger_tests= engine_manual_tests=
if command -v python3 >/dev/null 2>&1; then
    engine_manual_tests='engine-manual-name engine-manual-records'
    terminal_tests='tty-runtime tty-compile tty-restart tty-key tty-signal tty-foreground
                    tty-debug-foreground tty-debug-background'
    debugger_tests='dbg-stack dbg-captured dbg-reload dbg-restart dbg-error-continue
                    dbg-error-reload dbg-error-quit dbg-evaluation dbg-eof dbg-scope-loop
                    dbg-scope-frames dbg-scope-error dbg-scope-iflet dbg-scope-iflet-freed
                    dbg-scope-constructs dbg-scope-predecl dbg-eval-lines dbg-eval-error
                    dbg-paths dbg-borrowed dbg-path-local-names dbg-path-namespace dbg-path-nilable
                    dbg-path-qualified-captured dbg-path-qualified-local
                    dbg-path-qualified-token dbg-path-qualified-scope dbg-path-qualified-non-slot
                    dbg-path-static-late dbg-path-static-early dbg-path-static-scopes dbg-path-top-later
                    dbg-path-declarations dbg-path-qualified-declared-local
                    dbg-path-nested-static dbg-path-nested-local dbg-path-deep-qualified
                    dbg-path-nested-bindings dbg-path-nested-namespace
                    dbg-path-namespace-index dbg-path-namespace-field
                    dbg-path-namespace-indices dbg-path-namespace-nested-field
                    dbg-path-static-types dbg-set-enum-flags dbg-set-finite-float
                    dbg-line-break dbg-line-condition dbg-line-condition-types
                    dbg-line-condition-truth dbg-line-refuse dbg-line-step dbg-line-pause
                    dbg-line-same-line dbg-line-arm-midline dbg-line-reload dbg-line-restart
                    dbg-line-evaluation
                    dbg-line-return-if dbg-line-multiline dbg-line-condition-structs
                    dbg-line-reload-next dbg-line-reload-finish
                    dbg-line-evaluation-next dbg-line-evaluation-finish dbg-line-restart-step
                    dbg-line-loop-vars dbg-line-no-breaks'
else
    echo 'SKIP: terminal and debugger tests (python3 not available)'
fi

# The regular driver expects an engine-off binary. --engine also tests the debugger's text
# fallback when the engine is present but has no main window.
if [ "${2:-}" = --engine ]; then
    tests="engine-no-dump engine-dump engine-worker-always engine-worker-true
           $engine_manual_tests $debugger_tests"
else
    tests="state builtin $(seq 1 123) $terminal_tests debug-always debug-true debug-false
           debug-error debug-frame debug-frame-error $debugger_tests"
fi
passed=0 failed=0
for test in $tests; do
    case "$test" in
        state|builtin) set -- "${test}_test" ;;
        debug-always|debug-true|debug-false|debug-frame) set -- breakpoint_test "$test" ;;
        4[0-7]|debug-error|debug-frame-error) set -- restart_test "$test" ;;
        engine-*) set -- engine_debugger_test "$test" ;;
        4[89]|5[0-9]|79|88|99|115) set -- evaluation_test "$test" ;;
        11[7-9]|12[0-3]) set -- vector_storage_test "$test" ;;
        tty-*) set -- terminal_test "$test" ;;
        dbg-*) set -- debugger_test "$test" ;;
        *) set -- reload_test "$test" ;;
    esac
    if "$@"; then
        passed=$((passed + 1))
    else
        failed=$((failed + 1))
        echo "FAIL: $test"
        case "$test" in
            state) grep -n . "$tmp"/plain* "$tmp"/hot* || : ;;
            builtin) grep -n . "$tmp"/builtin* "$tmp"/count* "$tmp"/*rcstats* || : ;;
            *) grep -n . "$tmp/reload-$test"/out* || : ;;
        esac
    fi
done
printf 'hot reload tests: %s passed, %s failed\n' "$passed" "$failed"
[ "$failed" -eq 0 ]
