def version(): return "old"
def run():
    if version() == "new":
        // A second pending request would reload again here.
        if hot_reload(): return
        print "new"
        return
    let start = seconds_elapsed()
    print "ready"
    flush_output()
    while seconds_elapsed() - start < 1.0: pass()
    while seconds_elapsed() - start < 3.0:
        if hot_reload(): return
    print "old"
run()
