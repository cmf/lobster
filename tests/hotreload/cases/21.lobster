def before(n:int):
    return n + 1
var val = before(41)
var ratio = 2.5
var word = "abc"
struct Pos:
    x:int
    y:int
var point = Pos { 3, 4 }
def version(): return "old {val} {ratio} {word} ({point.x}, {point.y})"
