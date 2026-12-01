class A:
    n = 1
class B:
    n = 2
def get_type(): return typeof A
struct Stamp:
    id = get_type()
class Holder:
    stamp = Stamp {}
let a = Holder {}
def version(): return "old holder"
