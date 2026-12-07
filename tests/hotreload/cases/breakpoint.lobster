def helper(): breakpoint()
def run():
    switch command_line_arguments()[0]:
        case "debug-always": breakpoint()
        case "debug-true": breakpoint(true)
        case "debug-false": breakpoint(false)
        case "debug-frame": helper()
    print "continued"
run()
