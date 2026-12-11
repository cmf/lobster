def outer(n:int):
    let f = fn(): return n + 1 from outer
    f()
    return 0
let later = 7
print [1][outer(command_line_arguments().length)]
