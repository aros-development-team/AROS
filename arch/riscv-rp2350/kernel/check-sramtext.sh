#!/bin/sh

# RP2350_SRAMCODE (kernel_intern.h) runs while the XIP window can't be
# relied on: while the flash's QMI timing changes (cpuclock.c), and while
# QMI direct mode is on, when any access that reaches the QMI (flash or
# PSRAM, cached alias or not) is a bus error that stops the hart with no
# message. The check refuses the whole XIP window, 0x10000000-0x1fffffff,
# cache maintenance window included. A call, jump or data reference from
# that code back into the window is a mistake the compiler can't see: at
# -O0 a static inline helper stays a call into flash, and a string literal
# lives in flash .rodata. So the link checks it. After esp32p4's
# check-sramtext.sh; here the code is an input section at the start of
# .data, so the range comes from the __sramtext_start/__sramtext_end
# symbols.
#
# Reads the linked image, not the source: direct targets objdump prints
# (jal, branches, auipc pairs), and addresses built in a register with
# lui/auipc + addi/mv and then used or dereferenced. A linear lint over one
# function at a time, not a full data-flow proof.

set -eu

if [ "$#" -ne 2 ]; then
    echo "usage: $0 OBJDUMP ELF" >&2
    exit 2
fi

objdump=$1
image=$2

sym() {
    "$objdump" -t "$image" | awk -v s="$1" '$NF == s { print $1; exit }'
}
start=$(sym __sramtext_start)
end=$(sym __sramtext_end)
if [ -z "$start" ] || [ -z "$end" ]; then
    echo "error: $image has no __sramtext_start/__sramtext_end" >&2
    exit 1
fi

disassembly=$("$objdump" -d --start-address=0x"$start" --stop-address=0x"$end" "$image")
insns=$(printf '%s\n' "$disassembly" | awk '$1 ~ /^[0-9a-f]+:$/ && NF >= 3 { n++ } END { print n + 0 }')
if [ "$insns" -eq 0 ]; then
    echo "error: no code between __sramtext_start (0x$start) and __sramtext_end (0x$end)" >&2
    exit 1
fi

bad=$(printf '%s\n' "$disassembly" |
    awk '
    function hex_value(text,    i, digit, value) {
        value = 0
        for (i = 1; i <= length(text); i++) {
            digit = index("0123456789abcdef", tolower(substr(text, i, 1))) - 1
            if (digit < 0)
                return -1
            value = value * 16 + digit
        }
        return value
    }
    # The value of a decimal or 0x number, else 0 with number_valid 0
    function number_value(text,    negative, v) {
        number_valid = 0
        if (text !~ /^-?(0[xX][0-9a-fA-F]+|[0-9]+)$/)
            return 0
        negative = (substr(text, 1, 1) == "-")
        if (negative)
            text = substr(text, 2)
        v = (text ~ /^0[xX]/) ? hex_value(substr(text, 3)) : text + 0
        number_valid = 1
        return negative ? -v : v
    }
    function wrap_32(v) {
        v %= 4294967296
        return v < 0 ? v + 4294967296 : v
    }
    function sext_20(v) {
        return v >= 524288 ? v - 1048576 : v
    }
    function in_window(v) {
        return v >= 268435456 && v < 536870912        # 0x10000000-0x1fffffff
    }
    function forget_all(    r) {
        for (r in known) delete known[r]
    }
    function forget_call_clobbers(    r) {
        for (r in known)
            if (r ~ /^(ra|t[0-6]|a[0-7])$/)
                delete known[r]
    }
    function flag(why) {
        print $0 "    <- " why
    }

    # A new function: nothing known about its registers
    /^[0-9a-f]+ <[^>]+>:$/ {
        if ($0 !~ /<\.L[^>]+>:$/)
            forget_all()
        next
    }
    $1 !~ /^[0-9a-f]+:$/ || NF < 3 { next }

    {
        op = $3
        split($4, args, ",")
        rd = args[1]

        # A target or resolved address objdump prints, in the operands
        # or in its comment
        if ($0 ~ /(^|[^0-9a-f])1[0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f] </)
            flag("target in the XIP window")

        # Memory access or indirect jump through a known base
        if (op ~ /^(lb|lbu|lh|lhu|lw|sb|sh|sw|jalr|jr)$/) {
            m = ""
            for (i = 1; i in args; i++)
                if (args[i] ~ /\(/)
                    m = args[i]
            if (m == "")                    # jr a5, jalr a5
                m = "0(" args[1] ")"
            base = m
            sub(/.*\(/, "", base)
            sub(/\).*/, "", base)
            off = m
            sub(/\(.*/, "", off)
            o = number_value(off)
            if (!number_valid)
                o = 0
            if (base in known && in_window(wrap_32(known[base] + o)))
                flag("access through an XIP address")
        }

        if (op ~ /^(call|jal|jalr|tail)$/)
            forget_call_clobbers()

        # Track addresses built in registers
        if (rd ~ /^(ra|sp|gp|tp|t[0-6]|s[0-9]|s1[01]|a[0-7])$/ &&
            op !~ /^(sb|sh|sw|beq|bne|blt|bge|bltu|bgeu|beqz|bnez|bltz|bgez|blez|bgtz|j|jr|ret|call|tail)$/) {
            src = args[2]
            imm = args[3]
            had = (src in known)
            sv = had ? known[src] : 0
            delete known[rd]
            if (op == "lui") {
                v = number_value(src)
                if (number_valid)
                    known[rd] = wrap_32(sext_20(v) * 4096)
            } else if (op == "auipc") {
                v = number_value(src)
                pc = hex_value(substr($1, 1, length($1) - 1))
                if (number_valid)
                    known[rd] = wrap_32(pc + sext_20(v) * 4096)
            } else if (op == "addi" && had) {
                v = number_value(imm)
                if (number_valid)
                    known[rd] = wrap_32(sv + v)
            } else if (op == "mv" && had) {
                known[rd] = sv
            } else if (op == "li") {
                v = number_value(src)
                if (number_valid)
                    known[rd] = wrap_32(v)
            }
            if (rd in known && in_window(known[rd]))
                flag("XIP address in " rd)
        }
    }')

if [ -n "$bad" ]; then
    echo "error: RP2350_SRAMCODE (.sramtext) refers to the XIP window 0x10000000-0x1fffffff:" >&2
    printf '%s\n' "$bad" >&2
    exit 1
fi
