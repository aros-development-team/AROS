/*
    Copyright (C) 1995-2007, The AROS Development Team. All rights reserved.

    Find a tooltype entry from an array of tool types.
*/
#include "icon_intern.h"

/*****************************************************************************

    NAME */
#include <proto/icon.h>

        AROS_LH2(UBYTE *, FindToolType,

/*  SYNOPSIS */
        AROS_LHA(CONST STRPTR *, toolTypeArray, A0),
        AROS_LHA(CONST STRPTR,   typeName,      A1),

/*  LOCATION */
        struct IconBase *, IconBase, 16, Icon)

/*  FUNCTION
        Finds the supplied typeName inside the given toolTypeArray.
        Search is case-insensitive. The whole name must match, i.e. it must be
        followed by '=' or the end of the string. For example "CLI" doesn't
        match the tooltype "CLIPBOARD".

    INPUTS
        toolTypeArray  -  pointer to an array of tooltype strings.
        typeName      -  name of a specific tool-type.

    RESULT
        NULL if the tooltype wasn't found and a pointer to the value
        of the tooltype otherwise.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        MatchToolValue()

    INTERNALS

    HISTORY

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    
    ULONG typenamelen = 0;
    
    /* Make sure we have sane input parameters */
    if (toolTypeArray == NULL || typeName == NULL) return NULL;
    
    typenamelen = strlen(typeName);

    while (*toolTypeArray)
    {
        /* case insensitive compare */
        if (!Strnicmp (*toolTypeArray, typeName, typenamelen) )
        {
            /* the name must not be just the beginning of a longer one */
            if ( (*toolTypeArray)[typenamelen] == '=')
                return (*toolTypeArray + typenamelen + 1);
            if ( (*toolTypeArray)[typenamelen] == '\0')
                return (*toolTypeArray + typenamelen);
        }

        toolTypeArray ++;
    }

    return NULL;
    
    AROS_LIBFUNC_EXIT
} /* FindToolType */
