/*
 * This file implements the runtime module function, RemoveModule.
 */

//#define DEBUG 1
#include <aros/debug.h>

#include "dynmodule_modules.h"

#include <proto/dos.h>
#include <proto/exec.h>

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

int dynmoduleRemoveModule(const char *ifport)
{
    struct MsgPort      *replyport;
    struct MsgPort      *dmmport = NULL;

    D(bug("[DynLink] %s('%s')\n", __func__, ifport));

    if ((replyport = CreateMsgPort())) {
        __dynmodulemsg_t    msg;

        memset(&msg.Message, 0, sizeof(struct Message));
        msg.Message.mn_ReplyPort    = replyport;
        msg.IFMsgType               = DMIFMSG_Dispose;

        /* The module may delete its port at any time outside Forbid() */
        Forbid();
        if ((dmmport = FindPort(ifport)) != NULL)
            PutMsg(dmmport, (struct Message *)&msg);
        Permit();

        if (dmmport) {
            while (GetMsg(replyport) == NULL) {
                const struct MsgPort *curport;

                Delay(2);
                Forbid();
                curport = FindPort(ifport);
                Permit();
                if (curport != dmmport)
                    break;
            }
        }
        DeleteMsgPort(replyport);
    }
    else
        DYNMODULE_Exit(0);

    return (dmmport ? 1 : 0);
}
