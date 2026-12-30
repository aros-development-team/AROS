#include "async.h"

/*****************************************************************************

    NAME */
        AROS_LH3(AsyncFile *, OpenAsyncFromFH,

/*  SYNOPSIS */
        AROS_LHA(BPTR, handle, A0),
        AROS_LHA(OpenModes, mode, D0),
        AROS_LHA(LONG, bufferSize, D1),

/*  LOCATION */
        struct Library *, AsyncIOBase, 6, Asyncio)

/*  FUNCTION
        Creates an asynchronous I/O stream using an existing DOS file handle.
        The stream uses two buffers and, in read mode, may queue an initial
        read request before returning.

    INPUTS
        handle - Valid caller-owned DOS file handle; must not be BNULL.
        mode - MODE_READ, MODE_WRITE, or MODE_APPEND.
        bufferSize - Requested total buffer capacity in bytes, greater
            than zero. The actual capacity may be aligned or reduced.

    RESULT
        An AsyncFile pointer on success, or NULL on failure. IoErr()
        provides the available DOS error code.

    NOTES
        The caller retains ownership of handle. CloseAsync() releases the
        asynchronous stream and flushes pending writes but does not close
        the original DOS file handle. Keep that handle valid until the
        asynchronous stream is closed, then close it separately.
        MODE_APPEND seeks the supplied handle to end of file; an unsuccessful
        creation can therefore change its position. The caller still owns
        the handle after a failed creation.
        The reply port is bound to the creating task; do not use the same
        stream for concurrent operations from multiple tasks.

    SEE ALSO
        OpenAsync(), CloseAsync(), ReadAsync(), WriteAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	return( AS_OpenAsyncFH( handle, mode, bufferSize, FALSE ) );
        
        AROS_LIBFUNC_EXIT
}

