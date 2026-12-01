var value = 0
def version(): return "old"
while true:
    let local = [40, 2]
    if version() == "new":
        print "new {value}"
        break
    value = local[0] + local[1]
    print "ready"
    flush_output()
    let end = seconds_elapsed() + 2.0
    while seconds_elapsed() < end:
        if hot_reload(): break
    break
