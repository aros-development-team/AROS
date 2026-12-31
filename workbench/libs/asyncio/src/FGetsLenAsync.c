#include "async.h"

/*****************************************************************************

    NAME */
        AROS_LH4(APTR, FGetsLenAsync,

/*  SYNOPSIS */
        AROS_LHA(AsyncFile *, file, A0),
        AROS_LHA(APTR, buf, A1),
        AROS_LHA(LONG, numBytes, D0),
        AROS_LHA(LONG *, len, A2),

/*  LOCATION */
        struct Library *, AsyncIOBase, 16, Asyncio)

/*  FUNCTION
        Reads at most one line into a null-terminated buffer and reports
        the number of characters copied, including a retained newline.
        Unlike ReadLineAsync(), it does not discard the remainder of an
        overlong line.

    INPUTS
        file - Valid AsyncFile opened with MODE_READ.
        buf - Destination for a null-terminated string.
        numBytes - Destination capacity; must be greater than one.
        len - Output pointer receiving the copied character count.

    RESULT
        buf when one or more characters are copied, or NULL at immediate
        EOF, on a read error, or when arguments are rejected. For valid
        pointers, *len is initialized to zero before the read.

    NOTES
        The newline, when read, is included in *len. No newline is
        added when the input ends or fills the available space.

    SEE ALSO
        FGetsAsync(), ReadLineAsync(), ReadAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	UBYTE	*p;
	LONG	length = 0;

	if( !file || !buf || !len )
	{
		SetIoErr( ERROR_BAD_NUMBER );
		return( NULL );
	}
	if( !file->af_ReadMode )
	{
		SetIoErr( ERROR_OBJECT_WRONG_TYPE );
		return( NULL );
	}
	*len = 0;

	p = ( UBYTE * ) buf;

	/* Make room for \n and \0 */
	if( numBytes <= 1 )
	{
		/* Handle senseless cases */
		SetIoErr( ERROR_BAD_NUMBER );
		return( NULL );
	}

	--numBytes;

	/* An immediate EOF must not inherit an unrelated earlier IoErr(). */
	SetIoErr( 0 );

	while( TRUE )
	{
		UBYTE	*ptr;
		LONG	i, count;

		ptr = ( UBYTE * ) file->af_Offset;

		if( count = file->af_BytesLeft )
		{
			count = MIN( count, numBytes );

			for( i = 0; ( i < count ) && ( *ptr != '\n' ); ++i )
			{
				*p++ = *ptr++;
			}

			length += i;

			/* Check for valid EOL char */
			if( i < count )
			{
				/* MH: Since i < count, and count <= numBytes,
				 * there _is_ room for \n\0.
				 */
				*p++ = '\n';	/* "Read" EOL char */
				++i;
				length += 1;
			}

			file->af_BytesLeft -= i;
			file->af_Offset    += i;

			if( ( i >= numBytes ) || ( *( p - 1 ) == '\n' ) )
			{
				/* MH: It is enough to break out of the loop.
				 * no need to "waste" code by making a special
				 * exit here. ;)
				 */
				break;
			}

			numBytes -= i;
		}

		/* MH: numBytes must be at least 1 here, so there is still room
		 * for \n\0, in case we read \n.
		 */

		if( ReadAsync( file, p, 1 ) < 1 )
		{
			break;
		}

		--numBytes;
		++length;

		/* Stop at the EOL char, or when only the \0 still fits */
		if( ( *p++ == '\n' ) || ( numBytes <= 0 ) )
		{
			break;
		}
	}

	*p = '\0';
	*len = length;

	if( p == ( UBYTE * ) buf )
	{
		return( NULL );
	}

	return( buf );

        AROS_LIBFUNC_EXIT
}


/*****************************************************************************

    NAME */
        AROS_LH3(APTR, FGetsAsync,

/*  SYNOPSIS */
        AROS_LHA(AsyncFile *, file, A0),
        AROS_LHA(APTR, buf, A1),
        AROS_LHA(LONG, numBytes, D0),

/*  LOCATION */
        struct Library *, AsyncIOBase, 15, Asyncio)

/*  FUNCTION
        Reads at most one newline-delimited line into a null-terminated
        buffer without discarding input beyond the buffer capacity.

    INPUTS
        file - Valid AsyncFile opened with MODE_READ.
        buf - Destination for a null-terminated string.
        numBytes - Destination capacity; must be greater than one.

    RESULT
        buf when one or more characters are copied, including a partial
        line before a read error. NULL if no characters are copied or
        the arguments are rejected.

    NOTES
        A newline read from the file is retained in the buffer. This
        function delegates the operation to FGetsLenAsync().

    SEE ALSO
        FGetsLenAsync(), ReadLineAsync(), ReadAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	LONG	len;

	return( FGetsLenAsync( file, buf, numBytes, &len ) );

        AROS_LIBFUNC_EXIT
}
