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

wait_line() {
    while ! grep -Fq -- "$2" "$1"; do
        kill -0 "$pid" 2>/dev/null || return 1
        sleep 0.02
    done
}

change() {
    # Literal substitution, including embedded newlines.
    FROM=$1 TO=$2 perl -0pe 's/\Q$ENV{FROM}\E/$ENV{TO}/ or die "pattern not found\n"' \
        main.lobster > main.next && mv main.next main.lobster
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
        19) result='new 2 7' ;;
        21) result='new 42 2.5 abc (3, 4)' ;;
    esac
    fixture=$n
    case "$n" in
        30) fixture=29 ;;
        32|33) fixture=31 ;;
        35) fixture=34 ;;
        37) fixture=36 ;;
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
        10) reason='type changed: Added'; result=old
            change 'def version' 'class Added:
    a:int

def version' || exit 1 ;;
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
        16) reason='enum changed: E'; result=old
            change 'import "a.lobster"
import "b.lobster"' 'import "b.lobster"
import "a.lobster"' || exit 1 ;;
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
    esac
    case "$n" in
        2|19|36|37) ;;
        13) change 'ready 0' 'ready 1' || exit 1 ;;
        *) change 'return "old' 'return "new' || exit 1 ;;
    esac
    case "$n" in
        27) ;;
        28) kill -USR1 "$pid" && kill -USR1 "$pid" || exit 1 ;;
        *) kill -USR1 "$pid" || exit 1 ;;
    esac
    if [ "$n" = 13 ]; then
        wait_line "$output" 'ready 1' && change 'ready 1' 'ready 2' && kill -USR1 "$pid" &&
        wait_line "$output" 'ready 2' && change 'ready 2' 'new' && kill -USR1 "$pid" || exit 1
        expected=3
    fi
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
        41|45) cp "$cases/41.lobster" main.lobster || exit 1 ;;
        42|44) printf '%s\n' 'var broken =' > main.lobster || exit 1 ;;
        43) cp "$cases/43.lobster" main.lobster || exit 1 ;;
        46|47) cp "$cases/46.lobster" main.lobster || exit 1 ;;
    esac
    case "$n" in
        43|44|47) mkfifo commands || exit 1; input=commands ;;
    esac
    launch "$bin" --hot-reload main.lobster -- original-argument
    trap 'kill -KILL "$pid" 2>/dev/null || :; finish || :' EXIT
    case "$n" in
        43|44|47) exec 3>commands ;;
    esac
    case "$n" in
        41|45)
            wait_line "$output" 'ready 42' || exit 1
            if [ "$n" -eq 41 ]; then
                wait_line "$output.err" "$waiting" &&
                    printf '%s\n' init 'ready 42' | cmp - "$output" || exit 1
            fi
            change '    state += 1' '    print "fixed {state}"' &&
                change '    assert false' '    pass()' && kill -USR1 "$pid" || exit 1 ;;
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
        41|45) printf '%s\n' init 'ready 42' init 'ready 42' 'fixed 42' | cmp - "$output" &&
            [ "$(grep -Fxc "hot reload: pid $pid" "$output.err")" -eq 2 ] &&
            [ "$(grep -Fc 'assertion failed: false' "$output.err")" -eq 1 ] &&
            [ "$(grep -Fxc "$waiting" "$output.err")" -eq 1 ] ;;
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
            wait_line "$output.err" "hot reload refused: the program's set of types changed" ||
            exit 1 ;;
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
        50) printf '%s\n' 'entry old 1' 'end 1' | cmp - "$output" &&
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
    esac
)

terminal_test() (
    dir="$tmp/reload-$1"
    mkdir "$dir" && cd "$dir" || exit 1
    python3 -I "$testdir/terminal.py" "$bin" "$1" && clean out out.err
)

terminal_tests=
if command -v python3 >/dev/null 2>&1; then
    terminal_tests='tty-runtime tty-compile tty-restart tty-key tty-signal tty-foreground'
else
    echo 'SKIP: terminal tests (python3 not available)'
fi

passed=0 failed=0
for test in state builtin $(seq 1 59) $terminal_tests; do
    case "$test" in
        state|builtin) set -- "${test}_test" ;;
        4[0-7]) set -- restart_test "$test" ;;
        4[89]|5[0-9]) set -- evaluation_test "$test" ;;
        tty-*) set -- terminal_test "$test" ;;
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
