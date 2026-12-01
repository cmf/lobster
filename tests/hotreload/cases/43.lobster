def version(): return 0
def run():
    let phase = version()
    if phase == 2:
        if hot_reload(): return
        print "new"
        return
    let start = seconds_elapsed()
    print "ready {phase}"
    flush_output()
    if phase == 1:
        while seconds_elapsed() - start < 1.0: pass()
    while seconds_elapsed() - start < 4.0:
        if hot_reload(): return
run()
