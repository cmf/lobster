def init():
    print "init"
    return 42
var state = init()
def run():
    print "ready {state}"
    flush_output()
    state += 1
    let end = seconds_elapsed() + 1.0
    while seconds_elapsed() < end: pass()
    assert false
run()
