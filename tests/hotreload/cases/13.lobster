def warmup():
    pass()
warmup()
class Data:
    text:string
    num:int
let data = Data { "constant", 42 }
def version(): return "ready 0"
def run():
    let ver = version()
    assert data.text == "constant"
    print "id {typeof Data}"
    if ver == "new":
        print "new {data.num}"
        return
    print ver
    flush_output()
    let end = seconds_elapsed() + 2.0
    while seconds_elapsed() < end:
        if hot_reload(): return
run()
