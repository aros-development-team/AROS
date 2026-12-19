#include "async.h"

/*****************************************************************************

    NAME */
        AROS_LH3(AsyncFile *, OpenAsync,

/*  SYNOPSIS */
        AROS_LHA(const STRPTR, fileName, A0),
        AROS_LHA(OpenModes, mode, D0),
        AROS_LHA(LONG, bufferSize, D1),

/*  LOCATION */
        struct Library *, AsyncIOBase, 5, Asyncio)

/*  FUNCTION
        Opens a DOS file and prepares double-buffered asynchronous I/O.
        MODE_READ opens an existing file; MODE_WRITE creates or truncates
        the destination; MODE_APPEND prepares the file for appending.

    INPUTS
        fileName - DOS file name; must not be NULL.
        mode - MODE_READ, MODE_WRITE, or MODE_APPEND.
        bufferSize - Requested total buffer capacity in bytes, greater
            than zero. The actual capacity can change for block alignment
            or to accommodate available memory.

    RESULT
        An AsyncFile pointer on success, or NULL on failure. IoErr()
        provides the DOS error code.

    NOTES
        The returned handle owns the underlying DOS file handle and must
        be released with CloseAsync(). MODE_WRITE opens the destination
        before buffer allocation, so a failed allocation may still leave
        an existing destination truncated.
        An AsyncFile has one pending DOS packet and a task-associated
        reply port; do not share concurrent operations across tasks.

    SEE ALSO
        OpenAsyncFromFH(), CloseAsync(), ReadAsync(), WriteAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	static const WORD PrivateOpenModes[] =
	{
		MODE_OLDFILE, MODE_NEWFILE, MODE_READWRITE
	};
	BPTR		handle;
	AsyncFile	*file = NULL;

	if( !fileName || mode < MODE_READ || mode > MODE_APPEND || bufferSize <= 0 )
	{
		SetIoErr( ERROR_BAD_NUMBER );
		return( NULL );
	}

	if( handle = Open( fileName, PrivateOpenModes[ mode ] ) )
	{
		file = AS_OpenAsyncFH( handle, mode, bufferSize, TRUE );
	}

	return( file );

        AROS_LIBFUNC_EXIT
}
