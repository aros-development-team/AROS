# Copyright (C) 2026, The AROS Development Team. All rights reserved.

# Supply just the device types and channel indices needed by addroutines.h.
FILENAME ~ /ahi_def\.h$/ {
    if (($1 == "typedef" && $NF == "Fixed64;") || /^#define CD_/)
        print
    next
}
FILENAME ~ /addroutines\.h$/ {
    if (FNR == 1)
        print "#line 1 \"" FILENAME "\""
    print (/^#include/ ? "" : $0)
    next
}

# Keep the offset macros in source order, including each change of direction.
/^typedef long long LONGLONG;/ || /^#(define|undef) offset[if]/ { print }
/^Add(Longs?|71)(Mono|Stereo|71)B?\(ADDARGS(71)?\)$/ {
    print "#line " FNR - 1 " \"" FILENAME "\""
    print previous
    extracting = 1
}
extracting { print }
extracting && $0 == "}" {
    extracting = 0
    routines++
}
{ previous = $0 }
END {
    if (routines != 18) {
        print "Expected 18 AHI 32-bit mixing routines" > "/dev/stderr"
        exit 1
    }
}
