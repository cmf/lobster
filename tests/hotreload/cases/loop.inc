def run():
    let text = version()
    if text[0] == "n"[0]:
        print text
        return
    print "ready"
    flush_output()
    let end = seconds_elapsed() + 2.0
    while seconds_elapsed() < end and not exists_file("done"):
        if hot_reload(): return
    print text
