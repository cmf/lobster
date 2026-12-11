var value = command_line_arguments().length + 6
value++
print value
check(value)
var future = value + 1
future++
print future
def check(live:int): assert live > 100
