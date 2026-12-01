class Root:
    n = 9
class Tag<T> : Root
def tag<T>(q:T) -> Root: return Tag<T> {}
def make(): return tag(fn(x:int): x + 1)
let a = make()
def version(): return "old {a}"
