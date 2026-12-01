struct Tree:
    children:[Tree]
let keep = Tree { [Tree { [] }] }
print keep
def version(): return "old {keep}"
