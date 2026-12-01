abstract struct Choice
struct Number : Choice
    n:int
struct Token : Choice
    id = typeof string
let keep:[Number] = [Number { 99 }]
def version(): return "old {keep[0].n}"
