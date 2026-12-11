class Box:
    n:int
    name:string
class Holder:
    v:[Box]
def run(a:[Box], h:Holder):
    let one = a[0]
    let live = command_line_arguments().length + 41
    if live < 100:
        let expired = live + 10
        print expired
    print one.n
    if live == 41:
        h.v.pop()
        h.v.pop()
    assert live > 100
let vec = [Box { 1, "one" + string(1) }, Box { 2, "two" + string(2) }]
run(vec, Holder { vec })
