#include "async.h"

/*****************************************************************************

    NAME */
        AROS_LH2(LONG, WriteLineAsync,

/*  SYNOPSIS */
        AROS_LHA(AsyncFile *, file, A0),
        AROS_LHA(STRPTR, line, A1),

/*  LOCATION */
        struct Library *, AsyncIOBase, 14, Asyncio)

/*  FUNCTION
        Queues the bytes of a null-terminated string for asynchronous
        output, without writing the terminating null byte or adding a
        newline. Delegates to WriteAsync().

    INPUTS
        file - Valid AsyncFile opened with MODE_WRITE or MODE_APPEND.
        line - Non-NULL, null-terminated source string.

    RESULT
        Number of string bytes accepted into the write buffers, or -1
        when a detected write error prevents acceptance.

    NOTES
        A successful return does not guarantee that all bytes have been
        written to the file. A pending
        file-handler failure may be reported by a later write, SeekAsync(),
        or CloseAsync(). Supply a newline character explicitly when needed.
        Embedded null bytes terminate the string and are not written.

    SEE ALSO
        WriteAsync(), WriteCharAsync(), CloseAsync(), SeekAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	/* Since SAS/C have an inlined strlen... */
#if defined( NOEXTERNALS ) && !defined( __SAS )
	LONG	i = 0;
	STRPTR	s = line;

	while( *s )
	{
		++i, ++s;
	}

	return( WriteAsync( file, line, i ) );
#else
	return( WriteAsync( file, line, strlen( line ) ) );
#endif

        AROS_LIBFUNC_EXIT
}
