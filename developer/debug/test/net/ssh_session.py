#!/usr/bin/env python3
"""Exercise AROS sshd with OpenSSH. Use a configured test host with key auth."""

import argparse
from contextlib import ExitStack
from pathlib import Path
import select
import subprocess  # nosec B404 - the test drives the local OpenSSH clients
import tempfile
import time
import uuid

from sftp_handles import check_framing, check_sftp


def run(argv, **kwargs):
    return subprocess.run(argv, capture_output=True, timeout=60, **kwargs)  # nosec B603 - argument vector, no shell


def check_large_file(ssh):
    # A receiver may decline the offer before the file contents are sent.
    offer = run([*ssh, "C:scp -f /SYS/ssh-size-test.bin"],
                input=b"\0\1test receiver declined file\n")
    if offer.stdout != b"C0644 2147483665 ssh-size-test.bin\n" or offer.returncode == 255:
        raise RuntimeError(f"Incorrect large-file offer: {offer!r}")
    print("Correct classic SCP size for 2 GiB + 17 bytes", flush=True)


def check_requesters(ssh, name):
    def shell(script):
        return run(ssh, input=script, check=True).stdout.splitlines()

    # With a local requester enabled, either form waits for someone at the guest.
    missing = f"Dir {name}:"
    result = run([*ssh, missing])
    if result.returncode in (0, 255):
        raise RuntimeError(f"Unexpected exit status for a missing volume: {result}")
    marker = b"SSH_NEXT_COMMAND"
    if marker not in shell(f"FailAt 21\n{missing}\nEcho SSH_NEXT_COMMAND\n".encode()):
        raise RuntimeError("The remote shell did not continue after a DOS error")
    print("Remote command and shell returned from a DOS error", flush=True)


def open_session(ssh, cleanup):
    proc = subprocess.Popen(ssh, stdin=subprocess.PIPE,  # nosec B603 - explicit OpenSSH arguments
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
    cleanup.enter_context(proc)
    cleanup.callback(lambda: proc.kill() if proc.poll() is None else None)
    return proc


def ready(proc, marker, following=b""):
    proc.stdin.write(b"Echo " + marker + b"\n" + following)
    proc.stdin.flush()
    until = time.monotonic() + 20
    pending = b""
    while time.monotonic() < until:
        timeout = max(0, until - time.monotonic())
        if not select.select([proc.stdout], [], [], timeout)[0]:
            break
        chunk = proc.stdout.read(4096)
        if not chunk:
            break
        lines = (pending + chunk).split(b"\n")
        pending = lines.pop()
        if any(line.rstrip(b"\r") == marker for line in lines):
            return
    raise RuntimeError(f"No response to {marker!r} from SSH shell")


def check_sessions(ssh):
    with ExitStack() as cleanup:
        survivor = open_session(ssh, cleanup)
        ready(survivor, b"SSH_SESSION_READY")
        # Authenticated clients must release their pre-authentication slots.
        others = []
        for i in range(3):
            other = open_session(ssh, cleanup)
            ready(other, f"SSH_READY_{i}".encode())
            others.append(other)
        interrupted = open_session(ssh, cleanup)
        ready(interrupted, b"SSH_WAIT_READY", b"Wait 3\n")
        interrupted.terminate()
        interrupted.wait(timeout=10)
        out, err = survivor.communicate(b"Echo SSH_AFTER_DISCONNECT\n", timeout=20)
        if survivor.returncode or b"SSH_AFTER_DISCONNECT" not in out.splitlines():
            raise RuntimeError(f"Surviving SSH shell failed: {err!r}")
        for other in others:
            other.communicate(b"", timeout=20)
            if other.returncode:
                raise RuntimeError("An independent SSH shell did not exit cleanly")
        reconnect = run([*ssh, "Echo SSH_NEW_CONNECTION"], check=True)
        if b"SSH_NEW_CONNECTION" not in reconnect.stdout.splitlines():
            raise RuntimeError("New SSH connection did not execute its command")
    print("Independent sessions and reconnection passed", flush=True)


def check_transfers(ssh, scp, host, name):
    # The payload crosses many console reads and several SFTP packets.
    payload = bytes(range(256)) * 1025
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        tree = root / "tree"
        leaf = Path("one/two/three/payload")
        (tree / leaf.parent).mkdir(parents=True)
        (tree / leaf).write_bytes(payload)
        run([*ssh, f"MakeDir RAM:{name}"], check=True)
        try:
            for protocol, flags in (("sftp", []), ("classic", ["-O"])):
                remote = f"{host}:/RAM/{name}/{protocol}"
                run([*scp, *flags, "-r", str(tree), remote], check=True)
                dest = root / protocol
                run([*scp, *flags, "-r", remote, str(dest)], check=True)
                if (dest / leaf).read_bytes() != payload:
                    raise RuntimeError(f"{protocol} file contents differed")
                print(f"{protocol} recursive upload and download passed", flush=True)
            classic = f"RAM:{name}/classic"
            run([*ssh, f"MakeLink {classic}/alias {classic}/{leaf}"], check=True)
            dest = root / "without-link"
            download = run([*scp, "-O", "-r", f"{host}:/RAM/{name}/classic", str(dest)])
            if (download.returncode != 1 or (dest / "alias").exists() or
                    (dest / leaf).read_bytes() != payload):
                raise RuntimeError(f"Classic SCP did not skip the soft link: {download!r}")
            print("Classic SCP warned about the soft link and copied the file", flush=True)
        finally:
            run([*ssh, f"Delete RAM:{name} ALL QUIET"], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", help="SSH host alias for the AROS guest")
    parser.add_argument("-F", dest="config", help="OpenSSH configuration file")
    parser.add_argument("--large-file", action="store_true",
                        help="also check a 2 GiB + 17 byte file at SYS:ssh-size-test.bin")
    parser.add_argument("--fat-volume", help="also run SFTP handle checks on this writable DOS volume")
    args = parser.parse_args()
    if args.host.startswith("-"):
        parser.error("the host alias cannot start with a dash")
    opts = ["-oBatchMode=yes", "-oControlPath=none", "-oStrictHostKeyChecking=yes"]
    if args.config:
        opts += ["-F", args.config]
    ssh = ["ssh", *opts, "-T", args.host]
    scp = ["scp", *opts, "-q"]
    name = "ssh-test-" + uuid.uuid4().hex[:12]

    if args.large_file:
        check_large_file(ssh)
    check_requesters(ssh, name)
    check_sessions(ssh)
    check_sftp(ssh)
    check_framing(ssh)
    if args.fat_volume:
        check_sftp(ssh, args.fat_volume, check_permissions=False)
    check_transfers(ssh, scp, args.host, name)


if __name__ == "__main__":
    main()
