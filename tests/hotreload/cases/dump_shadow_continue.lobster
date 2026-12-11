def go(n:int) -> void:
    let live = n + 14
    let tag = n + 17
    let fnc = fn() -> void: print tag + 1
    call_function_value(fnc)
    print live
    if n:
        go(n - 1)
    else:
        assert live > 100
go(command_line_arguments().length + 2)
