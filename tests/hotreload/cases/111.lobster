abstract struct Choice<T>:
    data:T
struct Number<T> : Choice<T>
    n:int
struct Token<T> : Choice<T>
    id = typeof string
struct IntNumber = Number<int>
struct IntToken = Token<int>
let keep:[IntNumber] = [IntNumber { 3, 99 }]
def version(): return "old {keep[0].n}"
