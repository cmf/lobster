struct Point:
    x = 7
struct Middle:
    point:Point
class Holder:
    middle:Middle
def make(): return Holder { Middle { Point {} } }
let keep = make()
print keep
def version(): return "old"
