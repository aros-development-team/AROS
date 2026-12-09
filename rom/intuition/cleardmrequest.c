/*
    Copyright (C) 1995-2013, The AROS Development Team. All rights reserved.
    Copyright (C) 2001-2003, The MorphOS Development Team. All Rights Reserved.
*/

#include "intuition_intern.h"
#include "inputhandler_actions.h"

struct ClearDMRequestActionMsg
{
    struct IntuiActionMsg    msg;
    struct Window           *window;
    BOOL                     success;
};

static VOID int_cleardmrequest(struct ClearDMRequestActionMsg *msg,
                               struct IntuitionBase *IntuitionBase);

/*****************************************************************************

    NAME */
#include <proto/intuition.h>

        AROS_LH1(BOOL, ClearDMRequest,

/*  SYNOPSIS */
        AROS_LHA(struct Window *, window, A0),

/*  LOCATION */
        struct IntuitionBase *, IntuitionBase, 8, Intuition)

/*  FUNCTION
        Detach the DMRequest from the window

    INPUTS
        window - The window from which the DMRequest is to be cleared

    RESULT
        TRUE if requester could successfully be detached.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        SetDMRequest(), Request()

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    struct ClearDMRequestActionMsg msg;

    SANITY_CHECKR(window,FALSE)

    msg.window = window;

    DoSyncAction((APTR)int_cleardmrequest, &msg.msg, IntuitionBase);

    return msg.success;

    AROS_LIBFUNC_EXIT
} /* ClearDMRequest */


static VOID int_cleardmrequest(struct ClearDMRequestActionMsg *msg,
                               struct IntuitionBase *IntuitionBase)
{
    struct Window *window = msg->window;

    if (window->DMRequest && window->DMRequest->Flags & REQACTIVE)
    {
        msg->success = FALSE;
    }
    else
    {
        window->DMRequest = NULL;
        msg->success = TRUE;
    }
}
