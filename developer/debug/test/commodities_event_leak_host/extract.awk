# Copyright (C) 2026, The AROS Development Team. All rights reserved.

FNR == 1 {
    fn = FILENAME
    in_ef = 0
    in_ext = 0
    in_ih = 0
    seen_open = 0
    brace_top = 0
}

fn ~ /eventfuncs\.c$/ {
    if ($0 ~ /^static ULONG Extensions\[\]/) {
        in_ext = 1
    } else if ($0 ~ /^VOID FreeCxStructure\(/ || $0 ~ /^APTR AllocCxStructure\(/) {
        print "#line " FNR " \"eventfuncs.c\""
        in_ef = 1
        seen_open = 0
        brace_top = 0
    }
    if (in_ext) {
        print
        if ($0 ~ /^};/) {
            in_ext = 0
            ext_done = 1
        }
        next
    }
    if (in_ef) {
        print
        opens = gsub(/\{/, "{", $0)
        closes = gsub(/\}/, "}", $0)
        if (opens > 0) seen_open = 1
        brace_top += opens - closes
        if (seen_open && brace_top == 0) {
            in_ef = 0
            ef_done++
        }
    }
}

fn ~ /commodities_inputhandler\.c$/ {
    if (($0 ~ /^static void ProduceEvent\(/ || $0 ~ /^BOOL CopyInputEvent\(/) && $0 !~ /;/) {
        print "#line " FNR " \"commodities_inputhandler.c\""
        in_ih = 1
        seen_open = 0
        brace_top = 0
    }
    if (in_ih) {
        print
        opens = gsub(/\{/, "{", $0)
        closes = gsub(/\}/, "}", $0)
        if (opens > 0) seen_open = 1
        brace_top += opens - closes
        if (seen_open && brace_top == 0) {
            in_ih = 0
            ih_done++
        }
    }
}

END {
    if (ef_done < 2 || !ext_done || ih_done < 2) {
        print "Extraction failed: ef=" ef_done " ext=" ext_done " ih=" ih_done > "/dev/stderr"
        exit 1
    }
}
