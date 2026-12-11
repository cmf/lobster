def work(n:int):
    let live = n + 41
    print live
    assert live > 100
if is_worker_thread():
    work(command_line_arguments().length)
else:
    start_worker_threads(1)
    stop_worker_threads()
    print "end"
