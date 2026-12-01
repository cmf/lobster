var pick = 1
def add() [pick]: pick += 10
class Host:
    pick = 100
    def trigger(): add()
let h = Host {}
h.trigger()
print "{pick} {h.pick}"
def version(): return "old"
