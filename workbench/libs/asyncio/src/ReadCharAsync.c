#include "async.h"

/*****************************************************************************

    NAME */
        AROS_LH1(LONG, ReadCharAsync,

/*  SYNOPSIS */
        AROS_LHA(AsyncFile *, file, A0),

/*  LOCATION */
        struct Library *, AsyncIOBase, 11, Asyncio)

/*  FUNCTION
        Reads one byte from the current asynchronous read buffer or,
        when it is empty, through ReadAsync().

    INPUTS
        file - Valid AsyncFile opened with MODE_READ.

    RESULT
        Byte value from 0 through 255, or -1 if no byte was available
        or a read failed.

    NOTES
        The function may wait for a pending file-handler read. EOF and
        errors share the -1 return value; inspect the available DOS
        error state when distinguishing them is required.

    SEE ALSO
        ReadAsync(), PeekAsync(), OpenAsync()

*****************************************************************************/
{
        AROS_LIBFUNC_INIT

	UBYTE	ch;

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

	if( file->af_BytesLeft )
	{
		/* if there is at least a byte left in the current buffer, get it
		 * directly. Also update all counters
		 */

		ch = *file->af_Offset;
		--file->af_BytesLeft;
		++file->af_Offset;

		return( ch );
	}

	/* there were no characters in the current buffer, so call the main read
	 * routine. This has the effect of sending a request to the file system to
	 * have the current buffer refilled. After that request is done, the
	 * character is extracted for the alternate buffer, which at that point
	 * becomes the "current" buffer
	 */

	if( ReadAsync( file, &ch, 1 ) > 0 )
	{
		return( ch );
	}

	/* We couldn't read above, so fail */

	return( -1 );

        AROS_LIBFUNC_EXIT
}
