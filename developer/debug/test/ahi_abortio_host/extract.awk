# Copyright (C) 2026, The AROS Development Team. All rights reserved.
# Author: Michele Dipace (@kaffeine1)

# Keep the relevant sections intact, including their conditionals.
# The preceding line is the opening of the section comment.
/^\*\* (AbortIO|UpdateSilentPlayers) / {
    print "#line " NR - 1 " \"devcommands.c\""
    extracting = 1
}
extracting && /^\*\* (PerformIO|UpdateMasterVolume) / {
    extracting = 0
    sections++
}
extracting { print previous }
{ previous = $0 }
END {
    if (sections != 2) {
        print "Cannot locate the AbortIO, TermIO and UpdateSilentPlayers sections of devcommands.c" > "/dev/stderr"
        exit 1
    }
}
