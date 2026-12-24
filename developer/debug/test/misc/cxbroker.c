/* Copyright (C) 2026-2027, The AROS Development Team. All rights reserved. */

#include <aros/debug.h>
#include <proto/commodities.h>
#include <proto/exec.h>
#include <dos/dos.h>

static BOOL checkPort(struct MsgPort *port, int expected)
{
    struct Message *msg;
    BOOL valid = TRUE;

    while ((msg = GetMsg(port)))
    {
        if (CxMsgType((CxMsg *)msg) != CXM_COMMAND ||
            CxMsgID((CxMsg *)msg) != CXCMD_UNIQUE)
            valid = FALSE;
        ReplyMsg(msg);
        expected--;
    }
    return valid && expected == 0;
}

int main(void)
{
    static const UWORD flags[] =
        { NBU_DUPLICATE, NBU_NOTIFY, NBU_UNIQUE, NBU_UNIQUE | NBU_NOTIFY };
    struct MsgPort *low = CreateMsgPort(), *high = CreateMsgPort();
    struct NewBroker nb = {0};
    CxObj *first = NULL, *second = NULL;
    int rc = RETURN_FAIL;
    unsigned int i;

    if (!low || !high)
        goto done;
    nb.nb_Version = NB_VERSION;
    nb.nb_Name = nb.nb_Title = nb.nb_Descr = "AROS_CxBroker_Test";
    nb.nb_Port = low;
    first = CxBroker(&nb, NULL);
    nb.nb_Port = high;
    nb.nb_Pri = 5;
    second = CxBroker(&nb, NULL);
    if (!first || !second)
        goto done;

    nb.nb_Port = NULL;
    nb.nb_Pri = 0;
    rc = RETURN_OK;
    for (i = 0; i < sizeof(flags) / sizeof(flags[0]); i++)
    {
        LONG error = -1;
        CxObj *broker;
        BOOL lowOK, highOK;
        BOOL unique = (flags[i] & NBU_UNIQUE) != 0;

        nb.nb_Unique = flags[i];
        broker = CxBroker(&nb, &error);
        lowOK = checkPort(low, 0);
        highOK = checkPort(high, (flags[i] & NBU_NOTIFY) != 0);
        if ((broker == NULL) != unique || error != (unique ? CBERR_DUP : CBERR_OK) ||
            !lowOK || !highOK)
        {
            bug("CxBroker: flags %d error %ld lowOK %d highOK %d\n",
                flags[i], (long)error, lowOK, highOK);
            rc = RETURN_ERROR;
        }
        if (broker)
            DeleteCxObjAll(broker);
    }
done:
    if (second)
        DeleteCxObjAll(second);
    if (first)
        DeleteCxObjAll(first);
    if (high)
        DeleteMsgPort(high);
    if (low)
        DeleteMsgPort(low);
    return rc;
}
