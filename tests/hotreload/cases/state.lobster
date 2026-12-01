import std

struct State:
    tag:string
    values:[int]

let state = State { "{17}", [2, 3, 5] }
let values = state.values
var sum = 0
for values: sum += _
print "total: {state.tag}, {sum}"

def finish_early():
    print "early return"
    return from program

set_exit_code(7)
if command_line_arguments().length == 0: finish_early()
return print("last statement") from program
