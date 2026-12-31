#include "async.h"

/*****************************************************************************

    NAME */
        AROS_LH3(LONG, ReadAsync,

/*  SYNOPSIS */
        AROS_LHA(AsyncFile *, file, A0),
        AROS_LHA(APTR, buffer, A1),
        AROS_LHA(LONG, numBytes, D0),

/*  LOCATION */
        struct Library *, AsyncIOBase, 9, Asyncio)

/*  FUNCTION
        Copies data from the asynchronous read buffers into the caller's
        buffer. When necessary, waits for the pending DOS read packet and
        queues the next request.

    INPUTS
        file - Valid AsyncFile opened with MODE_READ.
        buffer - Destination of at least numBytes bytes when numBytes
            is positive.
        numBytes - Requested byte count; must not be negative.

    RESULT
        Number of bytes copied, zero for a zero-length request or end of
        file with no available data, or -1 on failure. Check IoErr() for
        error information.

    NOTES
        A positive request may block waiting for a DOS packet. An error
        may be returned after earlier bytes in the request were copied;
        -1 does not report that partial byte count.

    SEE ALSO
        OpenAsync(), PeekAsync(), ReadCharAsync(), SeekAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	LONG totalBytes = 0;
	LONG bytesArrived;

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

	/* if we need more bytes than there are in the current buffer, enter the
	 * read loop
	 */

	while( numBytes > file->af_BytesLeft )
	{
		/* drain buffer */
		CopyMem( file->af_Offset, buffer, file->af_BytesLeft );

		numBytes		-= file->af_BytesLeft;
		buffer			=  ( APTR ) ( ( IPTR ) buffer + file->af_BytesLeft );
		totalBytes		+= file->af_BytesLeft;
		file->af_BytesLeft	=  0;

		bytesArrived = AS_WaitPacket( file );

		if( bytesArrived <= 0 )
		{
			if( bytesArrived == 0 )
			{
				return( totalBytes );
			}

			return( -1 );
		}

		/* ask that the buffer be filled */
		AS_SendPacket( file, file->af_Buffers[ 1 - file->af_CurrentBuf ] );

		/* in case we tried to seek past EOF */
		if( file->af_SeekOffset > bytesArrived )
		{
			file->af_SeekOffset = bytesArrived;
		}

		file->af_Offset		= file->af_Buffers[ file->af_CurrentBuf ] + file->af_SeekOffset;
		file->af_CurrentBuf	= 1 - file->af_CurrentBuf;
		file->af_BytesLeft	= bytesArrived - file->af_SeekOffset;
		file->af_SeekOffset	= 0;
	}

	CopyMem( file->af_Offset, buffer, numBytes );
	file->af_BytesLeft	-= numBytes;
	file->af_Offset		+= numBytes;

	return( totalBytes + numBytes );

        AROS_LIBFUNC_EXIT
}
