class A:
    x:int
class B : A
class C : B
let c:A = C { 42 }
def version(): return "old {c.x}"
