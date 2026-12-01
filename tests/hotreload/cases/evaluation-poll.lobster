def version(): return "old"

def loop():
    print "entry {version()}"
    flush_output()
    while not exists_file("done"):
        if hot_reload(): return

loop()
