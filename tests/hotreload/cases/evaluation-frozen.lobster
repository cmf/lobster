var entries = 0

def run():
    entries += 1
    print "entry {entries}"
    flush_output()
    while not exists_file("done"):
        if hot_reload(): return
    print "end {entries}"

run()
print keep
