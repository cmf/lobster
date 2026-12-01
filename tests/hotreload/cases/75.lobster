class Animal:
    value:int
    def label(): return "animal"
class Feline : Animal
    def label(): return "feline"
class Cat<T> : Feline
    data:T
def cat() -> Animal: return Cat<int> { 5, 7 }
def pick() -> Animal: return cat()
let pet = pick()
def identify(a:Animal):
    return switch a:
        case Feline: "feline"
        default: "other"
def version(): return "old {pet is Feline} {identify(pet)} {pet.label()}"
