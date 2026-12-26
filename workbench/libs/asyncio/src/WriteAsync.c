#include "async.h"

/*****************************************************************************

    NAME */
        AROS_LH3(LONG, WriteAsync,

/*  SYNOPSIS */
        AROS_LHA(AsyncFile *, file, A0),
        AROS_LHA(APTR, buffer, A1),
        AROS_LHA(LONG, numBytes, D0),

/*  LOCATION */
        struct Library *, AsyncIOBase, 10, Asyncio)

/*  FUNCTION
        Copies data into the asynchronous write buffers and sends full
        buffers to the file handler. A pending transfer may complete after
        this function returns.

    INPUTS
        file - Valid AsyncFile opened with MODE_WRITE or MODE_APPEND.
        buffer - Source for numBytes bytes when numBytes is positive.
            A NIL: stream does not use this pointer.
        numBytes - Requested byte count; must not be negative.

    RESULT
        Number of bytes accepted into the buffered write path, zero for
        a zero-length request, or -1 on a detected error.

    NOTES
        A nonnegative return is not proof that all data reached the file.
        A pending write error may surface on a later write, SeekAsync(),
        or CloseAsync(). CloseAsync() is needed to flush the final buffer.
        For NIL:, accepted bytes are discarded without copying data.

    SEE ALSO
        OpenAsync(), WriteCharAsync(), SeekAsync(), CloseAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	LONG totalBytes = 0;

	if( !file )
	{
		SetIoErr( ERROR_INVALID_LOCK );
		return( -1 );
	}
	if( file->af_ReadMode )
	{
		SetIoErr( ERROR_OBJECT_WRONG_TYPE );
		return( -1 );
	}
	if( numBytes < 0 || ( numBytes > 0 && !buffer && file->af_Handler ) )
	{
		SetIoErr( ERROR_BAD_NUMBER );
		return( -1 );
	}
	if( !numBytes )
	{
		return( 0 );
	}

	/* this takes care of NIL: */
	if( !file->af_Handler )
	{
		file->af_Offset		= file->af_Buffers[ 0 ];
		file->af_BytesLeft	= file->af_BufferSize;
		return( numBytes );
	}

	while( numBytes > file->af_BytesLeft )
	{
		if( file->af_BytesLeft )
		{
			CopyMem( buffer, file->af_Offset, file->af_BytesLeft );

			numBytes	-= file->af_BytesLeft;
			buffer		=  ( APTR ) ( ( IPTR ) buffer + file->af_BytesLeft );
			totalBytes	+= file->af_BytesLeft;
		}

		if( AS_WaitPacket( file ) < 0 )
		{
			return( -1 );
		}

		/* send the current buffer out to disk */
		AS_SendPacket( file, file->af_Buffers[ file->af_CurrentBuf ] );

		file->af_CurrentBuf	= 1 - file->af_CurrentBuf;
		file->af_Offset		= file->af_Buffers[ file->af_CurrentBuf ];
		file->af_BytesLeft	= file->af_BufferSize;
	}

	CopyMem( buffer, file->af_Offset, numBytes );
	file->af_BytesLeft	-= numBytes;
	file->af_Offset		+= numBytes;

	return ( totalBytes + numBytes );

        AROS_LIBFUNC_EXIT
}
