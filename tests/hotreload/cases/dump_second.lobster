def check(x:int): assert x > 9
def run(n:int):
    check(index(n))
    let future = n + 3
    print future
    def index(v:int): return v + 1
    print 0
run(command_line_arguments().length)
