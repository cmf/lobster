def fty() -> int
struct S:
    action:fty
let item = S { fn(): 42 }
def invoke():
    let action_fn = item.action
    return action_fn()
print invoke()
def version(): return "old"
