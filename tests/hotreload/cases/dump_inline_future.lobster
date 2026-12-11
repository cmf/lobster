def run(n:int):
    let value = n + 7
    print value
    check(value)
    let future = value + 1
    print future
    def check(live:int): assert live > 100
    print value
run(command_line_arguments().length)
