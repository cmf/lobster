def F(i:int) -> int
def G(s:string) -> string
class Root:
    n = 9
class Tag<T> : Root
    callbacks:[T]? = nil
class TagF = Tag<F>
def make() -> Root: return TagF {}
let a = make()
def version(): return "old {a} {a is TagF}"
