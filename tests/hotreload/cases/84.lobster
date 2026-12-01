def F(i:int) -> int
def G(s:string) -> string
class Root:
    n = 9
class Tag<T> : Root
def make() -> Root: return Tag<F> {}
let a = make()
def version(): return "old {a is Tag<F>}"
