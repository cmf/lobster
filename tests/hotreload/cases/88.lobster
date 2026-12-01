def F(i:int) -> int
def G(s:string) -> string
class Root:
    n = 9
class Tag<T> : Root
var a:Root = Root {}
def version(): return "old {a}"
def run():
    print "entry {version()}"
    flush_output()
    while not exists_file("done"):
        if hot_reload(): return
run()
