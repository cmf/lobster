def broken(): return true
def run():
    if not broken():
        print "fixed"
        return
    print "ready"
    flush_output()
    while true:
        if hot_reload(): assert false
run()
