abstract struct Choice
struct Number : Choice
    n:int
struct Token : Choice
    id = typeof string
struct Outer:
    choice:Number
let keep = [Outer { Number { 99 } }]
def version(): return "old {keep[0].choice.n}"
