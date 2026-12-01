class Target:
    n = 7
def stamp() -> typeid: return typeof Target
let id = stamp()
def version(): return "old {id == typeof Target}"
