def go(n:int) -> void:
    let live = n + 14
    let tag = n + 17
    print live
    if n:
        let fnc = fn() -> void:
            print tag
            go(n - 1)
        call_function_value(fnc)
    else:
        assert live > 100
go(command_line_arguments().length + 2)
