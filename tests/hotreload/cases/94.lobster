class Tag<T>:
    n = 9
def slot<T>(q:T) -> Tag<T>?: return nil
let stash = slot(fn(x:int): x + 1)
def version(): return "old {stash}"
