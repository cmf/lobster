def recurse(n:int) -> void:
    let captured = string(n)
    def show(): print captured
    if n:
        recurse(n - 1)
    else:
        assert n > 0
    show()
recurse(2)
