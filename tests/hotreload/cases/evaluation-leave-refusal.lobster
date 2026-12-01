def fty() -> int
var keep:[fty]? = nil
var entries = 0

def run():
    entries += 1
    print "entry {entries}"
    flush_output()
    if entries != 1: return
    let end = seconds_elapsed() + 3.0
    while seconds_elapsed() < end:
        if hot_reload():
            let f:fty = fn(): 42
            let fs:[fty] = [f]
            keep = fs
            return

run()
