abstract struct Choice
struct Number : Choice
    n:int
struct Token : Number
    id = typeof string
def pick() -> Number: return Token { 99 }
let keep:[Number] = [pick()]
def version(): return "old {keep[0] is Token}"
