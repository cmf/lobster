class First:
    x:int
class Middle:
    x:int
class Last:
    x:int
let first = First { 1 }
let middle = Middle { 42 }
let last = Last { 3 }
print first
print last
def version(): return "old {middle.x}"
