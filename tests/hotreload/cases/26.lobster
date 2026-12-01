class Parent:
    x:int
class Child : Parent
class Other : Parent
def make() -> Parent: return Parent { 42 }
let parent = make()
def version(): return "old {parent.x}"
