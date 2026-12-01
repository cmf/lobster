def a():
    class Local:
        x:int
    return Local { 1 }
def b():
    class Local:
        y:int
    return Local { 2 }
print a()
print b()
def version(): return "old"
