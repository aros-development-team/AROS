#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>

#include <proto/asyncio.h>
#include <proto/exec.h>
#include <proto/dos.h>


#include <string.h>


/*****************************************************************************/


/* this macro lets us long-align structures on the stack */
#define D_S(type,name) char a_##name[ sizeof( type ) + 3 ]; \
			type *name = ( type * ) ( ( SIPTR ) ( a_##name + 3 ) & ~3 );

#ifndef MIN
#define MIN(a,b) ( ( a ) < ( b ) ? ( a ) : ( b ) )
#endif


/*****************************************************************************/


AsyncFile *AS_OpenAsyncFH( BPTR handle, OpenModes mode, LONG bufferSize, BOOL closeIt );
/* Packet ownership and the current (dp_Arg2, dp_Arg3) byte range are
 * private to one AsyncFile; callers must serialize operations per task.
 */
VOID AS_SendPacket( AsyncFile *file, APTR arg2 );
VOID AS_ResendPacket( AsyncFile *file );
LONG AS_WaitPacket( AsyncFile *file );
LONG AS_WriteAll( AsyncFile *file, APTR buffer, LONG size );
VOID AS_RequeuePacket( AsyncFile *file );
VOID AS_RecordSyncFailure( AsyncFile *file );

