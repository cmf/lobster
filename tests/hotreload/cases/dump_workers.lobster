if is_worker_thread():
    assert not is_worker_thread()
else:
    start_worker_threads(2)
    stop_worker_threads()
