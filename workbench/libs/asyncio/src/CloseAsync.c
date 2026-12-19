#include "async.h"


/* Synchronously finish the residual write buffer, including short writes.
 * An unsuccessful or zero-progress call fails without silently dropping data.
 * No public library vector or AsyncFile layout is added.
 */
LONG
AS_WriteAll( AsyncFile *file, APTR buffer, LONG size )
{
#ifdef ASIO_NOEXTERNALS
    struct DosLibrary *DOSBase = file->af_DOSBase;
#endif
    LONG done = 0;

    while( done < size )
    {
        LONG count;

        SetIoErr( 0 );
        count = Write( file->af_File,
            (APTR)( (IPTR)buffer + (ULONG)done ), size - done );

        if( count < 0 )
        {
            return( -1 );
        }
        if( count == 0 )
        {
            if( IoErr() == 0 )
            {
                SetIoErr( ERROR_DISK_FULL );
            }
            return( -1 );
        }
        if( count > size - done )
        {
            SetIoErr( ERROR_BAD_NUMBER );
            return( -1 );
        }
        done += count;
    }

    return( done );
}


/*****************************************************************************

    NAME */
        AROS_LH1(LONG, CloseAsync,

/*  SYNOPSIS */
        AROS_LHA(AsyncFile *, file, A0),

/*  LOCATION */
        struct Library *, AsyncIOBase, 7, Asyncio)

/*  FUNCTION
        Waits for any outstanding file-handler packet and flushes data
        remaining in the current write buffer. Closes the underlying DOS
        file handle if it is owned by this AsyncFile and frees the buffers.

    INPUTS
        file - AsyncFile returned by OpenAsync() or OpenAsyncFromFH().
            NULL is rejected with ERROR_INVALID_LOCK.

    RESULT
        Nonnegative on successful completion, or -1 on a detected
        write, packet, or DOS Close() error. After return the AsyncFile
        is no longer valid, including when a failure was reported.

    NOTES
        The DOS file handle passed to OpenAsyncFromFH() remains owned by
        its caller and is not closed. A nonnegative earlier WriteAsync()
        result only indicates acceptance into the asynchronous buffer;
        callers must also check this function's result. The first
        detected I/O error is retained if cleanup changes IoErr().

    SEE ALSO
        OpenAsync(), OpenAsyncFromFH(), WriteAsync(), SeekAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	LONG	result;
	LONG	firstError = 0;

	if( file )
	{
		result = AS_WaitPacket( file );
		if( result < 0 )
		{
			firstError = IoErr();
		}

		if( result >= 0 && !file->af_ReadMode &&
			file->af_BufferSize > file->af_BytesLeft )
		{
			result = AS_WriteAll( file,
				file->af_Buffers[ file->af_CurrentBuf ],
				file->af_BufferSize - file->af_BytesLeft );
			if( result < 0 )
			{
				firstError = IoErr();
			}
		}

		if( file->af_CloseFH && !Close( file->af_File ) && result >= 0 )
		{
			firstError = IoErr();
			result = -1;
		}

		FreeVec( file );
		if( result < 0 )
		{
			SetIoErr( firstError );
		}
	}
	else
	{
		SetIoErr( ERROR_INVALID_LOCK );
		result = -1;
	}

	return( result );

        AROS_LIBFUNC_EXIT
}
