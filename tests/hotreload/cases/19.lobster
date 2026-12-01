class A:
    x:int
class B : A
let object:A = B { 42 }
let child:B = B { 43 }
print child.x
def version(): return "old"
