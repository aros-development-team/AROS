# AROS SSH Suite

Secure Shell server, client, and key generation for AROS, built on libssh 0.12.2 + mbedTLS 3.6.7.

## Components

| Program | Description |
|---------|-------------|
| `sshd` | SSH server with interactive sessions, remote commands, and SFTP |
| `scp` | Server-side command for classic SCP transfers |
| `ssh` | SSH client — connect to remote hosts |
| `ssh-keygen` | Generate RSA key pairs for authentication |

## Quick Start

```
1> ssh-keygen
Generating RSA 2048-bit key pair...
Private key: ENVARC:SSH/id_rsa
Public key:  ENVARC:SSH/id_rsa.pub

1> SYS:System/Network/Services/sshd
sshd: AROS SSH Server 0.2 listening on port 22

1> ssh root@192.168.1.100
Connected to 192.168.1.100.
```

## Configuration

All config lives in `ENVARC:SSH/`:

| File | Purpose | Created by |
|------|---------|-----------|
| `host_key` | Server RSA private key (PEM) | `sshd` on first run |
| `authorized_keys` | Allowed public keys (OpenSSH format, one per line) | User |
| `password` | SHA-256 hex hash for password auth (optional) | User |
| `id_rsa` | Client private key (PEM) | `ssh-keygen` |
| `id_rsa.pub` | Client public key (OpenSSH format) | `ssh-keygen` |
| `known_hosts` | Trusted server fingerprints (SHA256) | `ssh` on first connect |

## Authentication

### Server (sshd)

1. **Public key** (preferred): Client presents a key listed in `ENVARC:SSH/authorized_keys`
2. **Password** (fallback): Only enabled if `ENVARC:SSH/password` exists. File contains a 64-char lowercase SHA-256 hex hash.

The listener admits up to four sessions awaiting authentication. A successful
login frees its slot for the next client. Before starting a worker, the
listener reserves one eighth of the free memory measured at startup (at least
2 MiB), plus 512 KiB per pending session. A worker has ten seconds to claim
its socket.

Username is always `root` — AROS is a single-user system.

To set the password, on AROS:
```
1> Sha256Sum TEXT "mypassword" QUIET >ENVARC:SSH/password
```
`Sha256Sum` (in `C:`) hashes the text as it is, with no newline added, and
`QUIET` leaves out the name, so the file holds just the 64 hex characters
(only the first 64 characters of the file are read). The password is then
on the command line, where the shell may keep it in its history.

The hash can also be made on another system, for example Linux:
```
$ printf '%s' 'mypassword' | sha256sum | cut -c1-64
```
and the 64 hex characters put in `ENVARC:SSH/password`. Note that AROS's
`Echo` has no `-n` option (it would print `-n` too): `Echo NOLINE` leaves
out the newline.

### Client (ssh)

1. Tries private key from `-i` flag or `ENVARC:SSH/id_rsa`
2. Falls back to password prompt (no echo)

## Usage

### ssh

```
ssh [-i keyfile] [-p port] [user@]host [command]
ssh -get remotefile              # Download file via SCP
ssh -put localfile               # Upload file via SCP
```

Examples:
```
1> ssh 192.168.1.1                    ; Interactive shell
1> ssh admin@server ls -la            ; Run command
1> ssh -i ENVARC:SSH/other_key host   ; Specific key
1> ssh -get server:/path/file         ; Download
1> ssh -put myfile server:/path/      ; Upload
```

### sshd

```
SYS:System/Network/Services/sshd              ; Start on port 22 (foreground)
Run >NIL: SYS:System/Network/Services/sshd     ; Start as background daemon
```

Send Ctrl-C or use `Break` on the `sshd` process to shut down the service.

### File transfer

OpenSSH 9 and later use the SFTP subsystem for `scp` by default. SFTP clients use paths
such as `/RAM/example.txt` and `/SYS/Prefs`.

```sh
scp example.txt root@aros:/RAM/example.txt
scp root@aros:/RAM/example.txt ./example-copy.txt
```

OpenSSH `scp -O` and the AROS client's `ssh -put` and `ssh -get` use the
classic SCP protocol. The server handles these transfers through `C:scp`.

Recursive classic SCP transfers support up to 64 directory levels. When
sending a directory, `C:scp` skips soft links and reports a warning to
the client. Classic SCP supports files up to 4 GiB minus one byte.

### ssh-keygen

```
ssh-keygen                            ; RSA 2048, default paths
ssh-keygen -t rsa -f SYS:mykey       ; Custom output path
```

## Architecture

```
+-------------+     +--------------+     +--------------+
|   ssh (C:)  |     |     sshd     |     | ssh-keygen   |
+------+------+     +------+-------+     +------+-------+
       |                   |                     |
       v                   v                     v
+------------------------------------------------------+
|                   libssh 0.12.2                      |
|        (session, channel, auth, scp, ed25519)        |
+----------------------------+-------------------------+
                             |
                             v
+------------------------------------------------------+
|                   mbedTLS 3.6.7                      |
|          (TLS, RSA, ECDH, SHA-256, AES)              |
+----------------------------+-------------------------+
                             |
                             v
+------------------------------------------------------+
|                bsdsocket.library                     |
|                (TCP/IP via AROSTCP)                   |
+------------------------------------------------------+

sshd shell session:

+----------+   console packets    +----------+
| SSH      |  ACTION_READ/WRITE   | new CLI  |
| Channel  | <------------------> | (Shell)  |
| (session |  the session task    |          |
|  task)   |  is its console      |          |
+----------+                      +----------+
```

The interactive shell's input and output are handles whose handler is the
session task itself: a read is answered with what the client has typed
(a pipe would hold every read until it had filled its buffer), the handles
are interactive so the shell prompts, and with a pty the session echoes and
edits the line and turns `^C` into a break for the shell's command. A
command given to `ssh` (`ssh aros List`) streams standard input, output,
and error over the channel and returns the command's exit status. Each
connection runs in a separate `sshd` process with its own socket and library state.

## Security Notes

- Host key: RSA 2048 or Ed25519, auto-generated on first `sshd` run
- Password stored as SHA-256 hash, never plaintext
- Known hosts verified by SHA-256 fingerprint
- No root/privilege escalation (AROS has no privilege levels)
- All keys stored in `ENVARC:` (persistent, survives reboot)

## Building

```
make workbench-network-sshd workbench-network-ssh workbench-network-ssh-keygen
```

Requires: `workbench-libs-libssh` and `workbench-libs-mbedtls` built first.

## Limitations

- No SSH agent forwarding
- No X11 forwarding
- No port forwarding / tunneling
