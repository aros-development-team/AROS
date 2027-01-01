#!/bin/sh

# Copyright @ 2004-2026, The AROS Development Team. All rights reserved.
# $Id$

SPOOFED_USER_AGENT="Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/125.0.0.0 Safari/537.36"

ALWAYSUNPACK="no"
LOCATION="./"
BASE="./"

error()
{    
    echo "$1"
    exit 1
}

usage()
{
    error "Usage: $1 -a archive [-s suffixes] [-ao archive_origins...] [-l location to download to] [-d dir to unpack to] [-po patches_origins...] [-p patch[:subdir][:patch options]...]"
}

fetch_mirrored()
{
    local origin="$1" file="$2" destination="$3" mirrosgroup="$4" mirrors="$5"
    local ret=false

    for mirror in $mirrors; do
        echo "Downloading from ${mirrosgroup}... "
        if fetch "${mirror}/$origin" "${file}" "$destination"; then
                ret=true
                break;
        fi
    done
    
    $ret
}

cache_base="https://github.com/aros-development-team/external-sources/raw/refs/heads/main"

fetch_ghcache()
{
    local origin="$1" file="$2" destination="$3"
    local ret=true

    # `origin` here is the path after "cache://"
    # Normalize away any leading slash
    local rel="${origin#/}"

    # Build a new HTTPS origin and reuse `fetch()` for actual HTTP handling
    local new_origin="$cache_base"
    if [ -n "$rel" ]; then
        new_origin="$cache_base/$rel"
    fi

    if ! fetch "$new_origin" "$file" "$destination"; then
        ret=false
    fi

    $ret
}

gnu_mirrors="http://mirror.netcologne.de/gnu http://ftpmirror.gnu.org http://ftp.gnu.org/pub/gnu"

fetch_gnu()
{
    local origin="$1" file="$2" destination="$3"
    local ret=true

    if ! fetch_mirrored "$origin" "${file}" "$destination" "GNU" "${gnu_mirrors}"; then
        ret=false
    fi

    $ret
}

archives_sources="http://archives.aros-exec.org https://arosarchives.os4depot.net"

fetch_archives()
{
    local origin="$1" file="$2" destination="$3"
    local ret=true

    if ! fetch_mirrored "$origin" "${file}" "$destination" "Archives" "${archives_sources}"; then
        ret=false
    fi

    $ret
}

# Note: at time of writing, the main SF download server redirects to mirrors
# and corrects moved paths, so we retry this server multiple times (in one
# wget call).
sf_mirrors="http://downloads.sourceforge.net"

fetch_sf()
{
    local origin="$1" file="$2" destination="$3"
    local ret=true

    if ! fetch_mirrored "$origin" "${file}" "$destination" "SourceForge" "${sf_mirrors}"; then
        ret=false
    fi

    $ret
}

github_mirrors="https://github.com"

fetch_github()
{
    local origin="$1" file="$2" destination="$3"
    local ret=true

    if ! fetch_mirrored "$origin" "$file" "$destination" "Github" "${github_mirrors}"; then
        ret=false
    fi

    $ret
}

curl_ftp()
{
    local curlsrc="$1" curloutput="$2"
    local curlextraflags=""
    local ret=true

    while :
    do
        if !  eval "curl -f --retry 3 --retry-connrefused $curlextraflags --speed-limit 1 --speed-time 15 -C - \"$curlsrc\" -o $curloutput"; then
            if test "$ret" = false; then
                break
            fi
            ret=false
            curlextraflags="--tlsv1 --tls-max 1.0"
        else
            ret=true
            break
        fi
    done

    $ret
}

curl_http() {
    local tryurl="$1" curloutput="$2"
    local curlextraflags=""
    local curlext=""
    local curlsrc
    local urlsrc
    local ret
    local state=0
    local triedorig=0

    local protocol

    if echo "$tryurl" | grep "prdownloads.sourceforge.net" >/dev/null; then
        if ! echo "$tryurl" | grep "/download" >/dev/null; then
            curlext="/download"
        fi
    fi

    protocol=$(echo "$tryurl$curlext" | cut -d':' -f1)

    urlsrc=$(curl -fsIL -o /dev/null -w "%{url_effective}" "$tryurl$curlext")
    if [ $? -ne 0 ]; then
        # In case an old confused server is encountered we assume TLS 1.0.
        # The system this script runs on might not support TLS 1.0,
        # and then we are out of luck, but we tried.
        # Servers of this kind should be super rare, but the fallback was
        # carried over from the original code using wget.
        urlsrc=$(curl --tlsv1 --tls-max 1.0 -fsIL -o /dev/null -w "%{url_effective}" "$tryurl$curlext")
    fi
    if [ $? -ne 0 ]; then
        curlsrc="$tryurl"
    else
        curlsrc="$urlsrc"
    fi

    while :; do
        eval "curl -fL --retry 3 --retry-connrefused $curlextraflags --speed-limit 1 --speed-time 15 -C - \"$curlsrc\" -o \"$curloutput\""
        ret=$?

        if [ $ret -eq 0 ]; then
            return 0
        fi

        # In case the requested URL was HTTP, but has been redirected to HTTPS with
        # SSL certificate failure (curl exit code 60) just use insecure mode
        # (we didnt care in the first place, since we use HTTP)
        if [ $ret -eq 60 ] && [ "$protocol" = "http" ] && [ $state -lt 3 ]; then
            curlextraflags="$curlextraflags -k"
            state=3
            continue
        fi

        # The HEAD probe above resolved the redirect for us, but some hosts
        # answer it with a signed, single use URL - GitLab serves package
        # files from object storage that way, and the signature covers the
        # probe request, so fetching it again with GET is refused. Retry the
        # original URL once and let curl follow the redirect itself. Only on
        # an HTTP error (22), so a stalled transfer still resumes instead.
        if [ $ret -eq 22 ] && [ $triedorig -eq 0 ] && [ "$curlsrc" != "$tryurl$curlext" ]; then
            triedorig=1
            curlsrc="$tryurl$curlext"
            rm -f "$curloutput"
            continue
        fi

        case $state in
            0)
                # First failure, try with older TLS
                curlextraflags="--tlsv1 --tls-max 1.1"
                state=1
                ;;
            1)
                # Second failure, spoof user agent and referer
                if ! echo "$tryurl" | grep "prdownloads.sourceforge.net" >/dev/null; then
                    curlextraflags="--tlsv1.2 --tls-max 1.2 -A \"$SPOOFED_USER_AGENT\" -e \"$curlsrc\""
                    state=2
                else
                    return 1
                fi
                ;;
            *)
                # Final failure, exit
                return 1
                ;;
        esac
    done
}

# Mirrors often answer a missing file with an HTML page and HTTP 200, which
# curl -f accepts as a successful download. Require an archive to start with
# the magic bytes of the format its name claims.
valid_archive()
{
    local path="$1" name="$2" magic="" magic_want=""
    magic=$(od -An -tx1 -N6 "$path" 2>/dev/null | tr -d ' \n')
    case "$name" in
        *.tar.gz | *.tgz | *.crate) magic_want="1f8b" ;;
        *.tar.bz2)                  magic_want="425a68" ;;
        *.tar.xz)                   magic_want="fd377a585a00" ;;
        *.zip)                      magic_want="504b0304" ;;
        *)                          return 0 ;;
    esac
    case "$magic" in
        "$magic_want"*) true ;;
        *)              false ;;
    esac
}

fetch()
{
    local origin="$1" file="$2" destination="$3"
    
    local protocol=""

    if echo "$origin" | grep ":" >/dev/null; then
        protocol=$(echo "$origin" | cut -d':' -f1)
    fi

    local ret=true
    
    trap 'rm -f "$destination/$file".tmp; exit' INT TERM

    case $protocol in
        https| http)
            if ! curl_http "$origin/$file" "$destination/$file.tmp"; then
                ret=false
            elif ! valid_archive "$destination/$file.tmp" "$file"; then
                echo "fetch: $origin/$file is not a valid archive, ignoring it"
                ret=false
            else
                mv "$destination/$file.tmp" "$destination/$file"
            fi
            rm -f "$destination/$file.tmp"
            ;;
        ftp)    
            if ! curl_ftp "$origin/$file" "$destination/$file.tmp"; then
                ret=false
            elif ! valid_archive "$destination/$file.tmp" "$file"; then
                echo "fetch: $origin/$file is not a valid archive, ignoring it"
                ret=false
            else
                mv "$destination/$file.tmp" "$destination/$file"
            fi
            rm -f "$destination/$file.tmp"
            ;;
        archives)
            if ! fetch_archives "${origin#*://}" "$file" "$destination"; then
                ret=false
            fi
            ;;
        gnu)
            if ! fetch_gnu "${origin#*://}" "$file" "$destination"; then
                ret=false
            fi
            ;;
        sf | sourceforge)
            if ! fetch_sf "${origin#*://}" "$file" "$destination"; then
                ret=false
            fi
            ;;
        github)
            if ! fetch_github "${origin#*://}" "$file" "$destination"; then
                ret=false
            fi
            ;;
        cache)
            if ! fetch_ghcache "${origin#*://}" "$file" "$destination"; then
                ret=false
            fi
            ;;
	*)
	    if test "$origin" = "$destination";  then
	        ! test -f "$origin/$file" && ret=false
	    else
	        if ! cp "$origin/$file" "$destination/$file.tmp" >/dev/null; then
		    ret=false
		else
		    mv "$destination/$file.tmp" "$destination/$file"
		fi
	    fi
	    ;;
    esac
    
    trap - TERM
    
    $ret
}

fetch_multiple()
{
    local origins="$1" file="$2" destination="$3"
    for origin in $origins; do
        echo "Trying     $origin/$file..."
        fetch "$origin" "$file" "$destination" && return  0
    done

    return 1
}

fetch_cached()
{ 
    local origins="$1" file="$2" suffixes="$3" destination="$4" foundvar="$5"
    
    local __dummy__
    foundvar=${foundvar:-__dummy__}
    
    export "$foundvar"=
    
    test -e "$destination" -a ! -d "$destination" && \
        echo "fetch_cached: \`$destination' is not a diretory." && return 1

    if ! test -e "$destination"; then
	echo "fetch_cached: \`$destination' does not exist. Making it."
	! mkdir -p "$destination" && return 1
    fi
    
    if test "x$suffixes" != "x"; then
        for sfx in $suffixes; do
	    fetch_multiple "$destination" "$file.$sfx" "$destination" && \
	        export "$foundvar"="$file.$sfx" && return 0
        done
       
	for sfx in $suffixes; do
	    fetch_multiple "$origins" "$file.$sfx" "$destination" && \
	        export "$foundvar"="$file.$sfx" && return 0
        done    
    else
        fetch_multiple "$destination" "$file" "$destination" && \
	    export "$foundvar"="$file" && return 0
        fetch_multiple "$origins" "$file" "$destination" && \
	    export "$foundvar"="$file" && return 0
    fi
    
    return 1
}

unpack()
{
    local location="$1" archive="$2" archivepath="$3";
    
    local old_PWD="$PWD"
    cd "$location"
    
    echo "Unpacking  \`$archive'..."
    
    local ret=true
    case "$archive" in
        *.tar.bz2)
	    if ! tar xfj "$archivepath/$archive"; then ret=false; fi
	    ;;
        *.tar.gz | *.tgz | *.crate)
	    # .crate is what crates.io serves: a gzipped tar
	    if ! tar xfz "$archivepath/$archive"; then ret=false; fi
	    ;;
        *.zip)
	    if ! unzip "$archivepath/$archive"; then ret=false; fi
	    ;;
        *.tar.xz)
	    if ! tar xfJ "$archivepath/$archive"; then ret=false; fi
	    ;;
	*)
	    echo "Unknown archive format for \`$archive'."
	    ret=false
	    ;;
    esac
	
    cd "$old_PWD"
    
    $ret
}

unpack_cached()
{
    local location="$1" archive="$2" archivepath="$3";

    if ! test -e "$location"; then
	echo "unpack_cached: \`$location' does not exist. Making it."
	! mkdir -p "$location" && return 1
    fi

    if ! test "$ALWAYSUNPACK" = "no" -a -f "$BASE/.${archive}.unpacked"; then
        if unpack "$location" "$archive" "$archivepath"; then
	    echo yes > "$BASE/.${archive}.unpacked"
	    true
	else
	    false
	fi
    fi
}

do_patch()
{
    local location="$1" patch_spec="$2";
    
    local old_PWD="$PWD"
    cd "$location"
    
    local patch="$(echo "$patch_spec": | cut -d: -f1)"
    local subdir="$(echo "$patch_spec": | cut -d: -f2)"
    local patch_opt="$(echo "$patch_spec": | cut -d: -f3 | sed -e "s/,/ /g")"
    local patch_cmd="patch -Z -E $patch_opt < $BASE/$patch"
        
    cd "${subdir:-.}"  2> /dev/null;
    
    local ret=true

    if ! eval "$patch_cmd" ; then
        ret=false
    fi

    cd "$old_PWD"
    
    $ret
}

patch_cached()
{
    local location="$1" patch="$2";
    
    local patchname="$(echo "$patch" | cut -d: -f1)"
    
    if test "x$patchname" != "x"; then
        if ! test -f "$BASE/.${patchname}.applied";  then
            if do_patch "$location" "$patch"; then
	        echo yes > "$BASE/.${patchname}.applied"
	        true
	    else
	        false
	    fi
        fi
    fi
}

# Identify the PID space this script runs in: on Linux, the boot ID of the
# running kernel plus the PID namespace. A host name does not identify one:
# containers, WSL distributions and separate MSYS2 or Cygwin installations on
# one PC share it, and two hosts can have the same name. Where the PID space
# cannot be identified nothing is printed, and a lock is never judged stale.
fetchlock_pidspace()
{
    local boot="" ns=""
    test "$(uname -s 2>/dev/null)" = "Linux" || return 0
    boot="$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)"
    ns="$(readlink /proc/self/ns/pid 2>/dev/null)"
    if test -n "$boot" && test -n "$ns"; then
        echo "$boot $ns"
    fi
}

# True only if the system reports that no process with PID $1 exists. Signal 0
# reaches the kernel's own check, which does not depend on what ps or /proc
# show: a live process of another user gives "Operation not permitted", only a
# missing one gives "No such process". Any other answer counts as alive.
fetchlock_pid_dead()
{
    local answer=""
    answer="$(LC_ALL=C; export LC_ALL; kill -0 "$1" 2>&1)" && return 1
    case "$answer" in
        *"No such process"*|*"no such process"*) return 0 ;;
    esac
    return 1
}

# Remove the lockfile only if it still holds $2 (a dead PID, or the invalid
# content of a corrupt lockfile), and say so with message $3. Reclaiming is
# serialised by a mkdir mutex: no new lock can be created while the lockfile
# exists, and only a reclaimer under the mutex removes a lockfile it does not
# own, so the content checked under the mutex stays the same until the rm.
# Nothing proves that the owner of a mutex is gone, so a mutex left by a fetch
# killed at this very point is reported and waited on, not removed.
fetchlock_reclaim()
{
    local lockfile="$1" expected="$2" message="$3" mutex="$1.reclaim" got=""
    if ! mkdir "$mutex" 2>/dev/null; then
        sleep 1
        return 1
    fi
    if got="$(2>/dev/null tr -d '\0' < "$lockfile")" && test "$got" = "$expected"; then
        echo "$message"
        rm -f "${lockfile}.host"
        rm -f "$lockfile"
    fi
    rmdir "$mutex" 2>/dev/null
    return 0
}

fetchlock()
{
    local location="$1" archive="$2" localbuild="$3" ;
    local notified=0 corrupt=0 busy=0 got=0 pid="" owner="" pidspace="";
    local lockfile="${location}/${archive}.fetch"

    mkdir -p "$location" 2>/dev/null
    pidspace="$(fetchlock_pidspace)"

    while :
    do
        # Create the lock atomically, already holding the PID: write a
        # private file, then hard-link it to the lockfile name, which fails
        # if the lockfile exists. The lockfile holds only the PID, as older
        # versions of this script expect.
        got=0
        if ! ( echo "$$" > "${lockfile}.$$" ) 2>/dev/null; then
            # The directory is not writable, so nothing can be locked.
            rm -f "${lockfile}.$$"
            break
        fi
        ln "${lockfile}.$$" "$lockfile" 2>/dev/null && got=1
        rm -f "${lockfile}.$$"
        if test "$got" -eq 0 && ! test -e "$lockfile"; then
            # No lock, yet the link failed: a filesystem without hard links.
            # Fall back to an exclusive create (noclobber).
            ( set -C; echo "$$" > "$lockfile" ) 2>/dev/null && got=1
        fi
        if test "$got" -eq 1; then
            trap "fetchunlock $location $archive" INT
            # Record which PID space holds the lock, so that a later fetch
            # in the same PID space can tell a lock left by a killed fetch.
            if test -n "$pidspace"; then
                echo "$$ $pidspace" > "${lockfile}.host"
            fi
            break
        fi

        if ! pid="$(2>/dev/null tr -d '\0' < "$lockfile")"; then
            # Released in the meantime, or not readable by this user. Either
            # way it says nothing about its owner.
            if test -e "$lockfile" && test "$notified" -ne 1; then
                echo "fetch.sh: waiting for a lockfile that cannot be read: $lockfile"
                notified=1
            fi
            sleep 1
            continue
        fi
        case "$pid" in
            ""|*[!0-9]*)
                # No valid PID: an older fetch.sh may be between creating
                # its lockfile and writing it, so reclaim only if it is
                # still invalid a second later.
                if test "$corrupt" -eq 1; then
                    fetchlock_reclaim "$lockfile" "$pid" \
                        "fetch.sh: removing corrupt lockfile (no valid PID): $lockfile"
                    corrupt=0
                    continue
                fi
                corrupt=1
                sleep 1
                continue
                ;;
        esac
        corrupt=0

        # A PID can only be checked in the PID space that wrote it.
        owner="$(2>/dev/null tr -d '\0' < "${lockfile}.host")"
        if test -n "$localbuild" || { test -n "$pidspace" && test "$owner" = "$pid $pidspace"; }; then
            if fetchlock_pid_dead "$pid"; then
                if fetchlock_reclaim "$lockfile" "$pid" \
                    "fetch.sh: removing stale lockfile (no process with PID: $pid)"; then
                    busy=0
                else
                    busy=$((busy + 1))
                    if test "$busy" -eq 10; then
                        echo "fetch.sh: waiting for another fetch to remove a stale lockfile; if none is running, remove $lockfile.reclaim"
                    fi
                fi
                continue
            fi
        fi

        if test "$notified" -ne 1; then
            echo "fetch.sh: waiting for process with PID: $pid to finish downloading..."
            notified=1
        fi
        sleep 1
    done
}

# Release our own lock: never remove one held by another fetch.
fetchunlock()
{
    local location="$1" archive="$2";
    local lockfile="${location}/${archive}.fetch"

    if test "$(2>/dev/null tr -d '\0' < "$lockfile")" = "$$"; then
        rm -f "${lockfile}.host"
        rm -f "$lockfile"
    fi
}


while test "x$1" != "x"; do
    case "$1" in
        -ao|-a|-s|-d|-po|-p|-b|-l|-rn)
            # Ensure there *is* a $2 (even if it's an empty string)
            if test $# -lt 2; then
                echo "Option $1 requires an argument."
                usage "$0"
            fi
            # If $2 is non-empty and starts with '-', treat as missing
            case "$2" in
                -*)
                    echo "Option $1 requires an argument."
                    usage "$0"
                    ;;
            esac
            case "$1" in
                -ao) archive_origins="$2";;
                -a)  archive="$2";;
                -s)  suffixes="$2";;
                -d)  destination="$2";;
                -po) patches_origins="$2";;
                -p)  patches="$2";;
                -b)  newbase="$2";;
                -l)  newlocation="$2";;
                -rn) renamedir="$2";;
            esac
            shift 2;;
        -f)
            ALWAYSUNPACK="yes"; shift 1;;
        *)
            echo "fetch: Unknown option \`$1'."
            usage "$0";;
    esac
done

test -z "$archive" && usage "$0"

archive_origins=${archive_origins:-.}
destination=${destination:-.}
LOCATION=${newlocation:-.}
BASE=${newbase:-${destination}}
patches_origins=${patches_origins:-.}

# Ensure LOCATION, destination, and BASE are absolute paths.
case "$LOCATION" in /*) ;; *) LOCATION="$PWD/$LOCATION" ;; esac
case "$destination" in /*) ;; *) destination="$PWD/$destination" ;; esac
case "$BASE" in /*) ;; *) BASE="$PWD/$BASE" ;; esac

fetchlockfile="$archive"
fetchlock "$LOCATION" "$fetchlockfile"

fetch_cached "$archive_origins" "$archive" "$suffixes" "$LOCATION" archive2

test -z "$archive2" && fetchunlock "$LOCATION" "$fetchlockfile" && error "fetch: Error while fetching the archive \`$archive'."
archive="$archive2"

for patch in $patches; do
    patch=$(echo "$patch" | cut -d: -f1)
    if test "x$patch" != "x"; then
        if ! fetch_cached "$patches_origins" "$patch" "" "$BASE"; then
            fetch_cached "$patches_origins" "$patch" "tar.bz2 tar.gz zip" "$BASE" patch2
            test -z "$patch2" && error "fetch: Error while fetching the patch \`$patch'."
            if ! unpack_cached "$destination" "$patch2" "$destination"; then
                fetchunlock "$LOCATION" "$fetchlockfile"
                error "fetch: Error while unpacking \`$patch2'."
            fi
        fi
    fi
done

if test "x$suffixes" != "x"; then
    if ! unpack_cached "$destination" "$archive" "$LOCATION"; then
        fetchunlock "$LOCATION" "$fetchlockfile"
        error "fetch: Error while unpacking \`$archive'."
    fi
fi
    
for patch in $patches; do
    if ! patch_cached "$destination" "$patch"; then
        fetchunlock "$LOCATION" "$fetchlockfile"
        error "fetch: Error while applying the patch \`$patch'."
    fi
done

fetchunlock "$LOCATION" "$fetchlockfile"
