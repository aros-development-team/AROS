#include "async.h"

/*****************************************************************************

    NAME */
        AROS_LH3(LONG, PeekAsync,

/*  SYNOPSIS */
        AROS_LHA(AsyncFile *, file, A0),
        AROS_LHA(APTR, buffer, A1),
        AROS_LHA(LONG, numBytes, D0),

/*  LOCATION */
        struct Library *, AsyncIOBase, 17, Asyncio)

/*  FUNCTION
        Copies bytes from the current asynchronous read buffer without
        consuming them. If that buffer is empty, the function first
        obtains a byte through ReadAsync() and restores it to the buffer.

    INPUTS
        file - Valid AsyncFile opened with MODE_READ.
        buffer - Destination of at least numBytes bytes when numBytes
            is positive.
        numBytes - Maximum byte count; must not be negative.

    RESULT
        Number of bytes copied, zero for a zero-length request or EOF,
        or -1 on a read error. The result can be shorter than numBytes.

    NOTES
        Peeking does not advance the caller-visible read position, but
        may wait for a pending read and initiate another DOS request.

    SEE ALSO
        ReadAsync(), ReadCharAsync(), SeekAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	if( !file )
	{
		SetIoErr( ERROR_INVALID_LOCK );
		return( -1 );
	}
	if( !file->af_ReadMode )
	{
		SetIoErr( ERROR_OBJECT_WRONG_TYPE );
		return( -1 );
	}
	if( numBytes < 0 || ( numBytes > 0 && !buffer ) )
	{
		SetIoErr( ERROR_BAD_NUMBER );
		return( -1 );
	}
	if( !numBytes )
	{
		return( 0 );
	}

	/* Try to fill a new buffer, if needed */
	if( !file->af_BytesLeft )
	{
		LONG	bytes;

		if( ( bytes = ReadAsync( file, &bytes, 1 ) ) <= 0 )
		{
			return( bytes );
		}

		/* Unread byte */
		--file->af_Offset;
		++file->af_BytesLeft;
	}

	/* Copy what we can */
	numBytes = MIN( numBytes, file->af_BytesLeft );
	CopyMem( file->af_Offset, buffer, numBytes );
	return( numBytes );

        AROS_LIBFUNC_EXIT
}
