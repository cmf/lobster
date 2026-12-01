class P:
    x:int

nonlocal var item:P
nonlocal var item:P = P { 17 }
print item.x
def version(): return "old"
