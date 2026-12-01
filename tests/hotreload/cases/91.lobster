class Root:
    n = 9
class Tag<T> : Root
class A:
    k = 1
class B:
    k = 2
def tag<T>(q:T) -> Root: return Tag<T> {}
def make(): return tag(typeof A)
let a = make()
def version(): return "old {a}"
