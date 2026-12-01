class State:
    x:int

def init():
    print "init"
    return State { 42 }

let state = init()
def version(): return "old {state.x}"
