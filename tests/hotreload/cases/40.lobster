def run():
    let args = command_line_arguments()
    if exists_file("started"):
        if hot_reload(): return
        print "second {args[0]}"
        return
    assert write_file("started", "yes")
    print "first {args[0]}"
    let end = seconds_elapsed() + 3.0
    while seconds_elapsed() < end:
        if hot_reload(): return
    print "no restart"
run()
