#!/bin/sh
set -eu

bin=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
cases=$(cd "$(dirname "$0")/cases" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' HUP INT TERM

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
    "$bin" "$@" >"$output" 2>&1 &
    pid=$!
    (
        sleep 10 &
        timer=$!
        trap 'kill "$timer" 2>/dev/null; exit 0' TERM
        wait "$timer"
        kill -KILL "$pid" 2>/dev/null && echo 'TIMEOUT' >>"$output"
    ) &
    watchdog=$!
    status=0
    wait "$pid" || status=$?
    kill "$watchdog" 2>/dev/null || :
    wait "$watchdog" || :
    exit "$status"
)

clean() {
    ! grep -Eq 'LEAKS FOUND|STRING CONSTANT REFERENCE COUNTS OFF|TIMEOUT' "$@"
}

state_test() {
    plain=0 hot=0
    run_case state "$tmp/plain" plain || plain=$?
    run_case state "$tmp/hot" hot || hot=$?
    [ "$plain" -eq 7 ] && [ "$hot" -eq 7 ] &&
        cmp "$tmp/plain" "$tmp/hot" &&
        grep -Fxq 'total: 17, 10' "$tmp/hot" &&
        grep -Fxq 'early return' "$tmp/hot" &&
        ! grep -Fq 'last statement' "$tmp/hot" && clean "$tmp/hot" || return 1

    plain=0 hot=0
    run_case state "$tmp/plain-final" plain final || plain=$?
    run_case state "$tmp/hot-final" hot final || hot=$?
    [ "$plain" -eq 7 ] && [ "$hot" -eq 7 ] &&
        cmp "$tmp/plain-final" "$tmp/hot-final" &&
        grep -Fxq 'total: 17, 10' "$tmp/hot-final" &&
        grep -Fxq 'last statement' "$tmp/hot-final" &&
        ! grep -Fq 'early return' "$tmp/hot-final" && clean "$tmp/hot-final"
}

builtin_test() {
    run_case builtin "$tmp/builtin" plain && run_case builtin "$tmp/builtin-hot" hot &&
        cmp "$tmp/builtin" "$tmp/builtin-hot" &&
        grep -Fxq 'hot_reload is false' "$tmp/builtin" && clean "$tmp/builtin" || return 1

    status=0
    run_case reference_count "$tmp/count" plain && grep -Fxq 'extra references: 0' "$tmp/count" ||
        return 1
    run_case reference_count "$tmp/count-hot" hot || status=$?
    [ "$status" -eq 1 ] &&
        grep -Fq 'cannot preserve reference_count() with top-level borrows' "$tmp/count-hot" &&
        ! grep -Fq 'extra references:' "$tmp/count-hot" && clean "$tmp/count-hot" || return 1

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

passed=0 failed=0
for test in state builtin; do
    if "${test}_test"; then
        passed=$((passed + 1))
    else
        failed=$((failed + 1))
        echo "FAIL: $test"
        if [ "$test" = state ]; then
            grep -n . "$tmp/plain" "$tmp/hot" "$tmp/plain-final" "$tmp/hot-final" || :
        else
            grep -n . "$tmp/builtin" "$tmp/builtin-hot" "$tmp/count" "$tmp/count-hot" \
                "$tmp/hot-rcstats" "$tmp/rcstats-hot" || :
        fi
    fi
done
printf 'hot reload tests: %s passed, %s failed\n' "$passed" "$failed"
[ "$failed" -eq 0 ]
