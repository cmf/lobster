def init():
    print "init"
    return 40
var count = init()
def version(): return "old"
def run():
    if version() == "new":
        print "new"
        return
    print "ready"
    flush_output()
    let end = seconds_elapsed() + 2.0
    while seconds_elapsed() < end:
        if hot_reload(): return
    print "old"
run()
