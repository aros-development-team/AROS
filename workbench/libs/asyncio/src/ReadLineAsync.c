#include "async.h"

/*****************************************************************************

    NAME */
        AROS_LH3(LONG, ReadLineAsync,

/*  SYNOPSIS */
        AROS_LHA(AsyncFile *, file, A0),
        AROS_LHA(APTR, buffer, A1),
        AROS_LHA(LONG, size, D0),

/*  LOCATION */
        struct Library *, AsyncIOBase, 13, Asyncio)

/*  FUNCTION
        Reads one newline-delimited line into a null-terminated buffer.
        If the input line is longer than the buffer, discards remaining
        characters through its newline or end of file.

    INPUTS
        file - Valid AsyncFile opened with MODE_READ.
        buffer - Destination for a string of up to size bytes.
        size - Buffer capacity in bytes; must be greater than one.

    RESULT
        Number of characters retained, excluding the terminating null.
        Zero indicates immediate EOF. -1 indicates an invalid argument,
        wrong file mode, or a detected underlying read failure.

    NOTES
        When truncation encounters a newline, the final retained
        character is replaced by that newline. This preserves the
        historic line-discarding behavior.

    SEE ALSO
        FGetsAsync(), FGetsLenAsync(), ReadAsync(), ReadCharAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	LONG	len = 0;

	if( !file )
	{
		SetIoErr( ERROR_INVALID_LOCK );
		return( -1 );
	}
	if( !buffer || size <= 1 )
	{
		SetIoErr( ERROR_BAD_NUMBER );
		return( -1 );
	}
	if( !file->af_ReadMode )
	{
		SetIoErr( ERROR_OBJECT_WRONG_TYPE );
		return( -1 );
	}

	/* First read any data up to the LF or the buffer is full */
	if( FGetsLenAsync( file, buffer, size, &len ) )
	{
		UBYTE	*end;

		end = ( ( UBYTE * ) buffer ) + len - 1;

		if( *end != '\n' )
		{
			UBYTE	ch = 0;

			/* We didn't reach EOF yet */
			while( TRUE )
			{
				UBYTE	*ptr;
				LONG	i, count;

				ptr = ( UBYTE * ) file->af_Offset;

				if( count = file->af_BytesLeft )
				{
					/* Scan for LF char in buffer */
					for( i = 0; ( i < count ) && ( *ptr != '\n' ); ++i, ++ptr )
					{
					}

					/* If i < count, then the loop above aborted
					 * due to LF char.
					 */
					if( i < count )
					{
						ch = '\n';
						++i;
					}

					file->af_BytesLeft -= i;
					file->af_Offset    += i;

					/* The LF may be the last char in the buffer */
					if( ch == '\n' )
					{
						/* All done */
						break;
					}
				}

				{
					LONG count = ReadAsync( file, &ch, 1 );
					if( count < 0 )
					{
						return( -1 );
					}
					if( count == 0 )
					{
						break;
					}
				}

				if( ch == '\n' )
				{
					/* All done */
					break;
				}
			}

			if( ch == '\n' )
			{
				/* Overwrite last char with LF */
				*end++ = '\n';
				*end = '\0';
			}
		}
	}
	else if( IoErr() != 0 )
	{
		return( -1 );
	}

	return( len );

        AROS_LIBFUNC_EXIT
}
