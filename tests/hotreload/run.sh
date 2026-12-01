#!/bin/sh
set -eu

bin=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
cases=$(cd "$(dirname "$0")/cases" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/lobster-hotreload.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT TERM

launch() {
    "$@" >"$output" 2>"$output.err" &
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

    status=0
    run_case reference_count "$tmp/count" plain && grep -Fxq 'extra references: 0' "$tmp/count" ||
        return 1
    run_case reference_count "$tmp/count-hot" hot || status=$?
    [ "$status" -eq 1 ] && session_pid "$tmp/count-hot" &&
        grep -Fq 'cannot preserve reference_count() with top-level borrows' "$tmp/count-hot.err" &&
        ! grep -Fq 'extra references:' "$tmp/count-hot" &&
        clean "$tmp/count" "$tmp/count.err" "$tmp/count-hot" "$tmp/count-hot.err" || return 1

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

passed=0 failed=0
for test in state builtin $(seq 1 39); do
    case "$test" in
        state|builtin) set -- "${test}_test" ;;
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
