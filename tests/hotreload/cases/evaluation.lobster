class State:
    value:int

let app = State { 42 }
var count = 1

def version(): return "old"

def run():
    count += 0
    print "entry {version()} {count}"
    flush_output()
    let end = seconds_elapsed() + 4.0
    while not exists_file("done") and seconds_elapsed() < end:
        if hot_reload(): return
    print "end {count}"

run(
)
assert version() == "old"
