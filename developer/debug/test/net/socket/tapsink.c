/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    A bsdsocket.library TCP server that accepts connections and never reads
    from them, for testing the stack under receive-memory pressure over a
    real network interface (e.g. the hosted tap.device): what a peer sends
    stays in the connections' receive buffers until they are closed.

    It listens on TCP <port> (default 7000) on all interfaces, accepts every
    connection for <seconds> (default 120), then closes them all and exits.

    Usage:  tapsink [PORT] [SECONDS]
*/

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/socket.h>

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <bsdsocket/socketbasetags.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAXCONN 128

struct Library *SocketBase = NULL;

int main(int argc, char **argv)
{
    int ls, i, n = 0, port = 7000, seconds = 120, on = 1;
    int conns[MAXCONN];
    struct sockaddr_in sa;
    fd_set rf;
    struct timeval tv;
    time_t end;

    if (argc > 1)
        port = (int)strtol(argv[1], NULL, 10);
    if (argc > 2)
        seconds = (int)strtol(argv[2], NULL, 10);
    if (port < 1 || port > 65535 || seconds < 1 || seconds > 86400) {
        printf("usage: tapsink [PORT 1-65535] [SECONDS 1-86400]\n");
        return 10;
    }

    SocketBase = OpenLibrary("bsdsocket.library", 3);
    if (SocketBase == NULL) {
        printf("tapsink: bsdsocket.library not available (is AROSTCP running?)\n");
        return 20;
    }
    SocketBaseTags(SBTM_SETVAL(SBTC_DTABLESIZE), MAXCONN + 8, TAG_END);

    ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) {
        printf("tapsink: socket() failed\n");
        CloseLibrary(SocketBase);
        return 20;
    }
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));

    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_len = sizeof(sa);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons((unsigned short)port);
    if (bind(ls, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(ls, MAXCONN) != 0) {
        printf("tapsink: cannot listen on port %d\n", port);
        CloseSocket(ls);
        CloseLibrary(SocketBase);
        return 20;
    }
    printf("tapsink: listening on port %d for %ds, never reading\n", port, seconds);

    end = time(NULL) + seconds;
    while (time(NULL) < end) {
        ULONG sigs = SIGBREAKF_CTRL_C;

        FD_ZERO(&rf);
        FD_SET(ls, &rf);
        tv.tv_sec = 1;
        tv.tv_usec = 0;
        if (WaitSelect(ls + 1, &rf, NULL, NULL, &tv, &sigs) < 0 || sigs)
            break;
        if (FD_ISSET(ls, &rf)) {
            int c = accept(ls, NULL, NULL);

            if (c >= 0) {
                if (n < MAXCONN)
                    conns[n++] = c;
                else
                    CloseSocket(c);
            }
        }
    }

    printf("tapsink: closing %d connections\n", n);
    for (i = 0; i < n; i++)
        CloseSocket(conns[i]);
    CloseSocket(ls);
    CloseLibrary(SocketBase);
    return 0;
}
