enum Fruit:
    apple
    banana
class Base:
    x:int
class Marker<T> : Base
let keep:[Base] = []::Marker<Fruit>
def version(): return "old {keep}"
