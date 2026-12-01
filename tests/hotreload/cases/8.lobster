if not is_worker_thread():
    start_worker_threads(1)
    stop_worker_threads()
if is_worker_thread(): return from program
def version(): return "old"
