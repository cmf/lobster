abstract struct Shape
struct Round : Shape
    radius:int
let keep:Shape = Round { 7 }
print keep
def version(): return "old"
