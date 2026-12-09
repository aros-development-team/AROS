"""AROS handle-identity checks over OpenSSH's SFTP v3 subsystem."""

from contextlib import ExitStack
from pathlib import PurePosixPath
import re
import socket
import stat
import struct
import subprocess  # nosec B404 - host regression drives the local OpenSSH client
import time
from typing import NamedTuple
import uuid


def uint32(value):
    return struct.pack(">I", value)


def string(value):
    if isinstance(value, PurePosixPath):
        value = str(value).encode()
    return uint32(len(value)) + value


class Attributes(NamedTuple):
    size: int
    uid: int
    gid: int
    mode: int
    atime: int
    mtime: int


class Session:
    def __init__(self, client, reader):
        """Negotiate SFTP v3 on an open SSH subsystem connection."""
        self.client = client
        self.reader = reader
        self.number = 0
        version = self.exchange(1, uint32(3))
        if version[:5] != b"\x02" + uint32(3):
            raise RuntimeError("The server did not negotiate SFTP v3")

    def exchange(self, opcode, body):
        self.client.sendall(string(bytes([opcode]) + body))
        header = self.reader.read(4)
        if len(header) != 4:
            raise RuntimeError("Missing SFTP packet length")
        size, = struct.unpack(">I", header)
        if not 1 <= size <= 256 * 1024:
            raise RuntimeError(f"Unexpected SFTP reply length {size}")
        data = self.reader.read(size)
        if len(data) != size:
            raise RuntimeError("Incomplete SFTP reply")
        return data

    def request(self, opcode, body, expected=101):
        self.number += 1
        reply = self.exchange(opcode, uint32(self.number) + body)
        kind, number = struct.unpack_from(">BI", reply)
        if kind != expected or number != self.number:
            raise RuntimeError(f"SFTP request {opcode} received unexpected reply {reply!r}")
        if kind == 101:
            status, = struct.unpack_from(">I", reply, 5)
            if status:
                raise RuntimeError(f"SFTP request {opcode} failed with status {status}")
        return reply[5:]

    def attrs(self, opcode, target):
        data = self.request(opcode, target, 105)
        flags, = struct.unpack_from(">I", data)
        if flags & 15 != 15:
            raise RuntimeError("AROS omitted expected fields from ATTRS")
        return Attributes(*struct.unpack_from(">QIIIII", data, 4))

    def create(self, path, directory, contents):
        if directory:
            self.request(14, string(path) + uint32(0))  # MKDIR
            return self.request(11, string(path), 102)  # OPENDIR
        flags = 1 | 2 | 8 | 32  # READ | WRITE | CREAT | EXCL
        handle = self.request(3, string(path) + uint32(flags) + uint32(0), 102)
        self.request(6, handle + struct.pack(">Q", 0) + string(contents))
        return handle

    def read_file(self, path):
        handle = self.request(3, string(path) + uint32(1) + uint32(0), 102)
        try:
            data = self.request(5, handle + struct.pack(">QI", 0, 1024), 103)
            size, = struct.unpack_from(">I", data)
            if size != len(data) - 4:
                raise RuntimeError("Incorrect SFTP DATA length")
            return data[4:]
        finally:
            self.request(4, handle)


def metadata(mode, mtime, size=None):
    # SFTP v3 carries access and modification times together.
    encoded = struct.pack(">III", mode, mtime, mtime)
    if size is None:
        return uint32(4 | 8) + encoded
    return uint32(1 | 4 | 8) + struct.pack(">Q", size) + encoded


def check_entry(session, path, directory, check_permissions):
    moved = path.with_name(path.name + "-renamed")
    handle = session.create(path, directory, b"original")
    session.request(18, string(path) + string(moved))  # RENAME
    replacement = session.create(path, directory, b"replacement")
    session.request(4, replacement)
    kind = stat.S_IFDIR if directory else stat.S_IFREG
    mode = kind | (0o750 if directory else 0o640)
    # Both dates are exactly representable even on FAT.
    old_time, target_time = 1600000000, 1650000000
    session.request(9, string(path) + metadata(kind | 0o600, old_time))  # SETSTAT
    before = session.attrs(17, string(path))

    session.request(10, handle + metadata(mode, target_time, None if directory else 3))
    current = session.attrs(8, handle)  # FSTAT
    if current != session.attrs(17, string(moved)) or stat.S_IFMT(current.mode) != kind:
        raise RuntimeError(f"FSTAT did not identify the renamed object: {current}")
    if current.mtime != target_time or (check_permissions and current.mode != mode):
        raise RuntimeError(f"FSETSTAT did not apply the requested metadata: {current}")
    session.request(4, handle)  # CLOSE may stamp a written AROS file.
    if session.attrs(17, string(moved)) != current or session.attrs(17, string(path)) != before:
        raise RuntimeError(f"CLOSE changed metadata on the renamed object or its replacement: {path}")
    if not directory and (current.size != 3 or session.read_file(moved) != b"ori" or
                          session.read_file(path) != b"replacement"):
        raise RuntimeError(f"FSETSTAT changed the wrong file contents: {path}")
    print(f"SFTP handle rename, FSTAT, FSETSTAT and CLOSE passed for {path}", flush=True)


def check_truncate(session, path):
    """An upload over a longer file replaces all of it, as OpenSSH's sftp
    and scp -s open the target with WRITE | CREAT | TRUNC."""
    handle = session.create(path, False, b"old line\n" * 9)
    session.request(4, handle)
    flags = 2 | 8 | 16  # WRITE | CREAT | TRUNC
    handle = session.request(3, string(path) + uint32(flags) + uint32(0), 102)
    session.request(6, handle + struct.pack(">Q", 0) + string(b"new\n"))
    session.request(4, handle)
    contents = session.read_file(path)
    if contents != b"new\n":
        raise RuntimeError(f"OPEN with TRUNC kept the old contents of {path}: {contents!r}")
    print(f"SFTP OPEN with TRUNC replaced the longer file {path}", flush=True)


def check_sftp(ssh, volume="RAM", check_permissions=True):
    if not re.fullmatch(r"[A-Za-z0-9_-]+", volume):
        raise ValueError("Expected a simple DOS volume label")
    root = PurePosixPath("/", volume, "ssh-sftp-" + uuid.uuid4().hex)
    with ExitStack() as fixtures:
        with ExitStack() as cleanup:
            client, peer = socket.socketpair()
            cleanup.enter_context(client)
            cleanup.enter_context(peer)
            proc = cleanup.enter_context(subprocess.Popen(  # nosec B603 - explicit OpenSSH arguments
                [*ssh[:-1], "-s", ssh[-1], "sftp"], stdin=peer, stdout=peer))
            cleanup.callback(lambda: proc.kill() if proc.poll() is None else None)
            peer.close()
            client.settimeout(20)
            reader = cleanup.enter_context(client.makefile("rb"))
            session = Session(client, reader)
            session.request(14, string(root) + uint32(0))
            fixtures.callback(subprocess.run, [*ssh, f"Delete {volume}:{root.name} ALL QUIET"],  # nosec B603
                             check=True, timeout=30)
            check_entry(session, root / "file", False, check_permissions)
            check_entry(session, root / "directory", True, check_permissions)
            check_truncate(session, root / "truncated")
            client.shutdown(socket.SHUT_WR)
            if proc.wait(timeout=20):
                raise RuntimeError("OpenSSH failed to close the SFTP subsystem")


def open_session(ssh, cleanup, buffer=None):
    client, peer = socket.socketpair()
    if buffer:
        # Let OpenSSH read a pipelined burst in one go.
        for end in (client, peer):
            end.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, buffer)
            end.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, buffer)
    cleanup.enter_context(client)
    cleanup.enter_context(peer)
    proc = cleanup.enter_context(subprocess.Popen(  # nosec B603 - explicit OpenSSH arguments
        [*ssh[:-1], "-s", ssh[-1], "sftp"], stdin=peer, stdout=peer))
    cleanup.callback(lambda: proc.kill() if proc.poll() is None else None)
    peer.close()
    client.settimeout(20)
    reader = cleanup.enter_context(client.makefile("rb"))
    return proc, Session(client, reader)


def framing_attempt(ssh, probes, size, delay):
    """Send a long LSTAT, a malformed request and a MKDIR that end exactly
    at SIZE bytes, then the second MKDIR after DELAY seconds."""
    mkdirs = [string(bytes([14]) + uint32(102 + i) + string(path) + uint32(0))
              for i, path in enumerate(probes)]
    broken = string(bytes([16]) + uint32(101))  # REALPATH without its path

    def lstat(name):
        return string(bytes([7]) + uint32(100) + string(probes[0].with_name(name)))
    filler = lstat("x" * (size - len(lstat("x")) + 1 - len(broken) - len(mkdirs[0])))
    with ExitStack() as cleanup:
        proc, session = open_session(ssh, cleanup, buffer=256 * 1024)
        try:
            session.client.sendall(filler + broken + mkdirs[0])
            if delay:
                time.sleep(delay)
            session.client.sendall(mkdirs[1])
        except (BrokenPipeError, ConnectionResetError):
            pass  # OpenSSH may already have left with the closed channel
        # Only the LSTAT in front of the malformed request may be answered.
        answered = []
        while len(header := session.reader.read(4)) == 4:
            length, = struct.unpack(">I", header)
            reply = session.reader.read(length)
            if len(reply) != length:
                break
            answered.append(struct.unpack_from(">I", reply, 1)[0])
        if any(number != 100 for number in answered):
            raise RuntimeError(f"SFTP answered after a malformed request: {answered}")
        proc.wait(timeout=20)


def check_framing(ssh, volume="RAM", attempts=20):
    """A request that cannot be parsed closes the channel, and requests the
    client pipelined behind it are not run.

    The malformed request is framed correctly and parsing it reads all of
    it, so the server consumes it and the MKDIR behind it stays queued in
    the channel. sshd stops polling once the channel is closed, so later
    data only reaches the SFTP server when its channel packet arrives in the
    same socket read as the malformed request. Whether it does depends on
    how OpenSSH cuts the stream into channel packets and how the server
    reads it, so the check varies the burst's length and the pause before
    the last MKDIR and repeats it; a server that runs requests after the
    close leaves one of the directories behind."""
    base = PurePosixPath("/", volume, "ssh-framing-" + uuid.uuid4().hex)
    probes = []
    for attempt in range(attempts):
        pair = [base.with_name(f"{base.name}-{attempt}{side}") for side in "ab"]
        probes += pair
        framing_attempt(ssh, pair, (16384, 32768)[attempt % 2], (attempt // 2 % 2) * 0.001)
    with ExitStack() as cleanup:
        proc, session = open_session(ssh, cleanup)
        found = []
        for path in probes:
            session.number += 1
            reply = session.exchange(7, uint32(session.number) + string(path))  # LSTAT
            if reply[0] != 101 or struct.unpack_from(">I", reply, 5)[0] != 2:
                found.append(path)
        session.client.shutdown(socket.SHUT_WR)
        proc.wait(timeout=20)
    for path in found:
        subprocess.run([*ssh, f"Delete {volume}:{path.name} QUIET"],  # nosec B603
                       check=False, timeout=30)
    if found:
        raise RuntimeError("SFTP ran requests pipelined behind a malformed one: " +
                           ", ".join(str(path) for path in found))
    print(f"SFTP closed the channel on a malformed request without running later requests"
          f" ({attempts} attempts)", flush=True)

