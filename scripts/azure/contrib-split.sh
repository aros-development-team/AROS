#!/bin/sh
#
# contrib-split.sh <contrib mmakefile.src> <part name> <target>...
#
# Splits the "contrib" metatarget in two, so that each half can be built by a
# job of its own. Reads the dependencies of "contrib" from the given
# mmakefile.src and writes two metatarget definitions to stdout:
#
#   contrib-part-<part name>   the targets named on the command line
#   contrib-part-other         every other dependency of "contrib"
#
# Both also depend on the targets of the first "contrib" rule in the file,
# which are what everything in contrib is built against (includes, linklibs
# and so on).
#
# The definitions are meant to be appended to the mmakefile.src they were
# read from. Dependencies are copied as they are written, so MetaMake still
# expands any variables in them and still ignores the ones that do not exist
# for the target being built.
#
# Fails if a target named on the command line is not a dependency of
# "contrib": the split would otherwise build it in neither half.

if [ $# -lt 3 ]; then
    echo "usage: $0 <contrib mmakefile.src> <part name> <target>..." >&2
    exit 2
fi

src="$1"
part="$2"
shift 2

if [ ! -r "$src" ]; then
    echo "$0: cannot read $src" >&2
    exit 1
fi

awk -v part="$part" -v names="$*" '
    BEGIN {
        nsplit = split(names, splitlist, " ")
        for (i = 1; i <= nsplit; i++)
            wanted[splitlist[i]] = 1
        rules = 0
        cont = 0
    }

    # Returns the dependencies on the line, and notes in "cont" whether the
    # rule carries on over the next line.
    function deps(text) {
        cont = (text ~ /\\[ \t]*$/)
        sub(/\\[ \t]*$/, "", text)
        return text
    }

    function add(text,    n, i, words) {
        n = split(text, words, " ")
        for (i = 1; i <= n; i++) {
            if (rules == 1) {
                common = common " " words[i]
            } else if (words[i] in wanted) {
                found[words[i]] = 1
                mine = mine " " words[i]
            } else {
                other = other " " words[i]
            }
        }
    }

    cont && /^#MM/ {
        line = $0
        sub(/^#MM-?[ \t]*/, "", line)
        add(deps(line))
        next
    }

    { cont = 0 }

    /^#MM-?[ \t]+contrib[ \t]*:/ {
        line = $0
        sub(/^#MM-?[ \t]+contrib[ \t]*:[ \t]*/, "", line)
        rules++
        add(deps(line))
    }

    END {
        if (rules == 0) {
            print "contrib-split: no contrib metatarget found" > "/dev/stderr"
            exit 1
        }
        for (i = 1; i <= nsplit; i++) {
            if (!(splitlist[i] in found)) {
                print "contrib-split: " splitlist[i] " is not a dependency of contrib" > "/dev/stderr"
                exit 1
            }
        }
        print ""
        print "#MM- contrib-part-" part " :" common mine
        print "#MM- contrib-part-other :" common other
    }
' "$src"
