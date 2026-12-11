def run(n:int):
    let index = fn(v:int): v + 1
    print [42][index(n)]
    let later = n + 7
    print later
run(command_line_arguments().length)
