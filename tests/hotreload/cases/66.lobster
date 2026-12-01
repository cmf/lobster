struct Point:
    x:int
    y:int
class Holder:
    point:Point
let keep = Holder { Point { 1, 2 } }
print keep
def version(): return "old"
