# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

# Keep the AbortIO and TermIO sections intact, including their conditionals.
# The preceding line is the opening of the section comment.
/^\*\* AbortIO / {
    print "#line " NR - 1 " \"devcommands.c\""
    extracting = 1
}
extracting && /^\*\* PerformIO / { exit }
extracting { print previous }
{ previous = $0 }
END {
    if (!extracting || $0 !~ /^\*\* PerformIO /) {
        print "Cannot locate the AbortIO and TermIO sections of devcommands.c" > "/dev/stderr"
        exit 1
    }
}
