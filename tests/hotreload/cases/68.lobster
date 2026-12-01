class Handles:
    listeners:[resource<tcplistener>] = []
    sockets:[resource<tcpsocket>] = []
let keep = Handles {}
print keep
def version(): return "old {keep}"
