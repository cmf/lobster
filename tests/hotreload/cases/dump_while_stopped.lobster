if is_worker_thread():
    while workers_alive() and not read_file("release"): 0
    assert not is_worker_thread()
else:
    start_worker_threads(1)
    assert is_worker_thread()
