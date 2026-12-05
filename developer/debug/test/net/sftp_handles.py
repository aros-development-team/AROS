"""AROS handle-identity checks over OpenSSH's SFTP v3 subsystem."""

from contextlib import ExitStack
from pathlib import PurePosixPath
import re
import socket
import stat
import struct
import subprocess  # nosec B404 - host regression drives the local OpenSSH client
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
            client.shutdown(socket.SHUT_WR)
            if proc.wait(timeout=20):
                raise RuntimeError("OpenSSH failed to close the SFTP subsystem")
