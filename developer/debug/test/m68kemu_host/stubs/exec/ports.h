#pragma once
#define EXEC_PORTS_H
#include <exec/types.h>
struct __attribute__((__may_alias__)) MinNode { struct MinNode *mln_Succ, *mln_Pred; };
struct __attribute__((__may_alias__)) MinList { struct MinNode *mlh_Head, *mlh_Tail, *mlh_TailPred; };
struct __attribute__((__may_alias__)) Node { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; signed char ln_Pri; char *ln_Name; };
struct __attribute__((__may_alias__)) List { struct Node *lh_Head, *lh_Tail, *lh_TailPred; UBYTE lh_Type; UBYTE l_pad; };
#define NT_MSGPORT 4
#define NT_MESSAGE 5
#define NT_FREEMSG 6
#define NT_REPLYMSG 7
#define PF_ACTION 7
#define PA_SIGNAL 0
#define PA_IGNORE 2
struct MsgPort
{
    struct Node mp_Node;
    UBYTE mp_Flags;
    UBYTE mp_SigBit;
    void *mp_SigTask;
    struct List mp_MsgList;
};
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };
struct IORequest;
