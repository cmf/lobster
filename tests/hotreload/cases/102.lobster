class Target:
    n = 7
struct Stamp:
    id:typeid<Target> = typeof Target
class Holder:
    stamp = Stamp {}
let holder = Holder {}
def version(): return "old {holder.stamp.id == typeof Target}"
