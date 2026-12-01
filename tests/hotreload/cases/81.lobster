struct Point:
    x:int
    y:int
def make(): return [[Point { 1, 2 }]]
let keep = make()
def version(): return "old {keep}"
