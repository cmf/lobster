def warmup():
    pass()
warmup()
class Base:
    value:int
    def name(): return "base"
class Child : Base
    def name(): return "child"
def make(child:bool) -> Base:
    if child: return Child { 42 }
    return Base { 9 }
let obj = make(true)
let base = make(false)
print "before id {typeof Child}"
def version(): return "old"
