enum Fruit:
    apple
    banana
abstract struct Choice
struct Snack : Choice
    fruit:Fruit
struct Other : Choice
    number:int
class Holder:
    choice:Choice
let keep = Holder { Snack { apple } }
print keep
def version(): return "old {keep}"
