/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: special main function for code which has to use special *nix features.
          This function gets called from a function with a similar name statically
          linked with the program. This is so to make the program not depend on a
          particular libc version.

*/

#include <aros/debug.h>

#include LC_LIBDEFS_FILE

#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/lists.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <aros/startup.h>

#include <setjmp.h>
#include <string.h>
#include <stdlib.h>
#include <sys/param.h>

#include "__upath.h"

static BOOL clone_vars(struct MinList *old_vars);
static void restore_vars(struct MinList *old_vars);
static void free_vars(struct MinList *vars);
static void update_PATH(void);

/*****************************************************************************
    NAME
        int __posixc_nixmain(

    SYNOPSIS
        int (*main)(int argc, char *argv[]), int argc, char *argv[])

    FUNCTION
        Run a program entry point with POSIXC Unix-style path handling.

    INPUTS
        main - Program entry point. Must not be NULL.
        argc - Argument count passed unchanged to main.
        argv - Argument vector passed to main. If argv and argv[0] are non-NULL,
            the first pointer must be writable and its string must contain
            an AmigaDOS-style program path. The callback must accept the
            supplied argc and argv.

    RESULT
        The program exit-status slot after main returns or the runtime exit
        path jumps back here. A normal callback return is stored in that slot.
        If no slot exists, the final return value is zero.

        Failure to duplicate the converted program path returns RETURN_FAIL
        without calling main. Failure to clone local variables stores
        RETURN_FAIL in the exit-status slot, if present, and skips main.

    NOTES
        This is the startup entry used by programs linked with Unix-path
        support. Call only from an initialized DOS process with the POSIXC
        and standard-C startup state established. It is not a general-purpose
        callback wrapper and must not be nested or called from a worker task.

        Unix-style path handling is enabled before setup and remains enabled.
        When present, argv[0] is temporarily replaced by an allocated converted
        path. The original pointer is restored and the replacement is freed
        on the cleanup path. Other argument pointers are passed unchanged.
        The callback must not free or retain the temporary program-path string.

        Local variables are cloned and restored around the callback unless
        the parent POSIXC base is marked as a vfork or exec parent. In that
        case the existing local-variable environment is used directly. If
        PATH is absent, startup attempts to derive it from the CLI path list;
        individual conversion or allocation failures can omit entries.

        Cleanup runs after normal callback return or a runtime exit through
        the installed jump target. It is not guaranteed for other control
        transfers or abrupt process termination.

    BUGS
        A failed path conversion is passed to strdup() without a NULL check.
        This path can invalidate startup or later exit processing.

        PATH construction errors are not reported, and its temporary buffer
        is not freed. An existing PATH, including an empty value, is retained.

    SEE ALSO
        __stdc_get_errorptr(), __stdc_set_exitjmp(), exit()

*****************************************************************************/

int __posixc_nixmain(int (*main)(int argc, char *argv[]), int argc, char *argv[])
{
    struct PosixCIntBase *PosixCBase, *pPosixCBase;
    int *errorptr = __stdc_get_errorptr();
    char *old_argv0 = NULL;
    char *new_argv0 = NULL;
    struct MinList old_vars;

    D(bug("__posixc_nixmain: @begin, Task=%x\n", FindTask(NULL)));
    PosixCBase = (struct PosixCIntBase *)__aros_getbase_PosixCBase();

    /* Trigger *nix path handling on.  */
    PosixCBase->doupath = 1;

    /* The command line is also in the buffer of the input handle, where
       ReadArgs() takes it from. A *nix program gets it in argv and reads
       its input as a file: the handle must not go on counting the command
       line as file data that was read ahead. */
    {
        struct FileHandle *fh = BADDR(Input());

        if (fh && fh->fh_Pos < fh->fh_End)
            fh->fh_Pos = fh->fh_End = 0;
    }

    /* argv[0] usually contains the name of the program, possibly with the full
       path to it. Here we translate that path, which is an AmigaDOS-style path,
       into a unix-style one.  */
    if (argv && argv[0])
    {
        new_argv0 = strdup(__path_a2u(argv[0]));
        if (new_argv0 == NULL)
            return RETURN_FAIL;

        old_argv0 = argv[0];
        argv[0] = new_argv0;
    }

    /* Here we clone environment variables. We do this because
       if we've been invoked as a coroutine via dos.library/RunCommand()
       rather than as a newly created process, then we share our env variables
       with the caller, but we do not want that. It's kind of wasteful to do
       it even if we've been started as a fresh process, though, so if we can
       we avoid it.
       The cloning does not need to be performed if flags of parent have VFORK_PARENT
       or EXEC_PARENT flags */
    pPosixCBase = __GM_GetBaseParent(PosixCBase);
    D(bug("__posixc_nixmain: pPosixCBase = %x, Task=%x\n", pPosixCBase, FindTask(NULL)));
    if (!pPosixCBase || !(pPosixCBase->flags & (VFORK_PARENT | EXEC_PARENT)))
    {
        D(bug("__posixc_nixmain: Cloning LocalVars"));
        if (!clone_vars(&old_vars))
        {
            if (errorptr)
                *errorptr = RETURN_FAIL;
            goto err_vars;
        }
    }

    /* If the PATH variable is not defined, then define it to be what CLI's path list
       points to.  */
    if (!getenv("PATH"))
        update_PATH();

    /* Call the real main.  */
    jmp_buf exitjmp, dummyjmp;
    if (setjmp(exitjmp) == 0)
    {
        int ret;

        __stdc_set_exitjmp(exitjmp, dummyjmp);

        ret = (*main)(argc, argv);
        if (errorptr)
            *errorptr = ret;
    }
    else
        D(bug("__posixc_nixmain: setjmp() != 0\n"));

    /* The exit target must not stay in this function once it returns: the
       functions registered with atexit() are only run after that, and one of
       them calling exit() would jump into a stack frame that is gone.  */
    __stdc_set_exitjmp(dummyjmp, exitjmp);

    D(bug("__posixc_nixmain: pPosixCBase = %x, Task=%x\n", pPosixCBase, FindTask(NULL)));
    if (!pPosixCBase || !(pPosixCBase->flags & (VFORK_PARENT | EXEC_PARENT)))
        restore_vars(&old_vars);

err_vars:

    /* Restore the old argv[0].  */
    if (old_argv0 != NULL)
    {
        free(new_argv0);
        argv[0] = (char *)old_argv0;
    }

    D(bug("__posixc_nixmain: @end, Task=%x\n", FindTask(NULL)));

    return (errorptr != NULL) ? *errorptr : 0;
}

/* Clone the process' environment variables list. Once this function returns,
   the _cloned_ vars are used in place of the old ones.

   Returns the old list's content in the old_vars argument. Use this list only as
   argument to restore_vars() and for _nothing_ else.

   If this function fails, then FALSE is returned, otherwise TRUE is returned.

   One might argue that the whole affair is solved the wrong way around, that is
   clone_vars() should return the _cloned_ list and restore_vars() should be really
   named replace_vars() and take the cloned list as argument and replace the current
   one with that one, but doing it this way means breaking any programs which saved
   vars list's internals before invoking this program, although that is not even guaranteed
   to work normally, as the called program could change the env list anytime...  Well,
   in either case it doesn't do much of a difference, since the same amount of operations
   would be performed, only the order would change. */

BOOL clone_vars(struct MinList *old_vars)
{
    struct MinList l;
    struct LocalVar *lv, *newVar;
    struct Process *me;

    NEWLIST(&l);

    me = (struct Process *)FindTask(NULL);
    /* Copied and adapted from rom/dos/createnewproc.c. Perhaps there should
       be a public function for this?  */
    ForeachNode(&me->pr_LocalVars, lv)
    {
        size_t copyLength = strlen(lv->lv_Node.ln_Name) + 1 + sizeof(struct LocalVar);

        newVar = (struct LocalVar *)AllocVec(copyLength, MEMF_PUBLIC);
        if (newVar == NULL)
        {
            free_vars(&l);
            return FALSE;
        }

        memcpy(newVar, lv, copyLength);
        newVar->lv_Node.ln_Name = (char *)newVar + sizeof(struct LocalVar);
        if (lv->lv_Len)
        {
            newVar->lv_Value = AllocMem(lv->lv_Len, MEMF_PUBLIC);

            if (newVar->lv_Value == NULL)
            {
                FreeVec(newVar);
                free_vars(&l);
                return FALSE;
            }

            memcpy(newVar->lv_Value, lv->lv_Value, lv->lv_Len);
        }
        else
        {
            /* lv_Len of 0 is a valid case for empty string, lv_Value is NULL */
            newVar->lv_Value = NULL;
        }

        ADDTAIL(&l, newVar);
    }

    *old_vars = me->pr_LocalVars;

    if (IsListEmpty((struct List *)&l))
    {
        /* Nothing to link in: an empty list header refers to itself, so
           the copy of one made here would refer to this stack frame.  */
        NEWLIST(&me->pr_LocalVars);
    }
    else
    {
        me->pr_LocalVars = l;

        l.mlh_Head->mln_Pred     = (struct MinNode *)&me->pr_LocalVars.mlh_Head;
        l.mlh_TailPred->mln_Succ = (struct MinNode *)&me->pr_LocalVars.mlh_Tail;
    }

    return TRUE;
}

/* Restores the old env var's list content */
static void restore_vars(struct MinList *old_vars)
{
    struct Process *me = (struct Process *)FindTask(NULL);

    free_vars(&me->pr_LocalVars);
    me->pr_LocalVars = *old_vars;
}

/* taken from rom/dos/createnewproc.c.  */
static void free_vars(struct MinList *vars)
{
    struct LocalVar *varNode;
    struct Node     *tempNode;

    ForeachNodeSafe(vars, varNode, tempNode)
    {
        FreeMem(varNode->lv_Value, varNode->lv_Len);
        Remove((struct Node *)varNode);
        FreeVec(varNode);
    }
}

/* setenv("PATH", current_cli_path, 1) */
static void update_PATH(void)
{
    typedef struct
    {
        BPTR next;
        BPTR lock;
    } PathEntry;

    #define PE(x) ((PathEntry *)(BADDR(x)))

    UBYTE aname[PATH_MAX]; /* PATH_MAX ought to be enough; it would be too complicated
                              handling aname dynamically (thanks to our sucky dos.library).  */
    char *PATH = NULL;
    size_t PATH_len = 0;
    PathEntry *cur;
    struct CommandLineInterface *cli = Cli();

    /* No cli, no luck.  */
    if (cli == NULL)
        return;

    for
    (
        cur = PE(cli->cli_CommandDir);
        cur != NULL;
        cur = PE(cur->next)
    )
    {
        char *new_PATH;
        const char *uname;
        size_t uname_len;

        if (NameFromLock(cur->lock, aname, sizeof(aname)) == DOSFALSE)
            continue;

        D(bug("aname = %s\n", aname));

        uname = __path_a2u((const char *)aname);
        if (!uname)
            continue;
        uname_len = strlen(uname);

        D(bug("uname = %s\n", uname));

        new_PATH = realloc(PATH, PATH_len + uname_len + 1);
        if (!new_PATH)
            continue;
        PATH = new_PATH;

        memcpy(PATH + PATH_len, uname, uname_len);
        PATH_len += uname_len;
        PATH[PATH_len++] = ':';

        D(bug("PATH_len = %d, PATH = %.*s\n", PATH_len, PATH_len, PATH));
    }

    if (PATH)
    {
        PATH[PATH_len ? (PATH_len - 1) : 0] = '\0';

        setenv("PATH", PATH, 1);
    }
}
