#include "async.h"


/* Wait for the outstanding DOS packet and preserve prior errors. For
 * ACTION_WRITE, a short positive completion retransmits only the remaining
 * range. Zero progress and replies larger than the requested range fail.
 * ErrorReport() retries the same range rather than restarting a write.
 */
LONG
AS_WaitPacket( AsyncFile *file )
{
	LONG bytes;

	if( file->af_PacketPending )
	{
		while( TRUE )
		{
			/* This enables signalling when a packet comes back to the port */
			file->af_PacketPort.mp_Flags = PA_SIGNAL;

			/* Wait for the packet to come back, and remove it from the message
			 * list. Since we know no other packets can come in to the port, we can
			 * safely use Remove() instead of GetMsg(). If other packets could come in,
			 * we would have to use GetMsg(), which correctly arbitrates access in such
			 * a case
			 */
			Remove( ( struct Node * ) WaitPort( &file->af_PacketPort ) );

			/* set the port type back to PA_IGNORE so we won't be bothered with
			 * spurious signals
			 */
			file->af_PacketPort.mp_Flags = PA_IGNORE;

			/* mark packet as no longer pending since we removed it */
			file->af_PacketPending = FALSE;

			bytes = file->af_Packet.sp_Pkt.dp_Res1;

			if( bytes >= 0 )
			{
				/* A handler must not report beyond the requested range. */
				if( bytes > file->af_Packet.sp_Pkt.dp_Arg3 )
				{
					SetIoErr( ERROR_BAD_NUMBER );
					AS_RecordSyncFailure( file );
					return( -1 );
				}

				if( !file->af_ReadMode && bytes < file->af_Packet.sp_Pkt.dp_Arg3 )
				{
					if( bytes == 0 )
					{
						/* No progress: never loop indefinitely. */
						/* A packet reply carries the authoritative DOS error. */
						SetIoErr( file->af_Packet.sp_Pkt.dp_Res2 ?
							file->af_Packet.sp_Pkt.dp_Res2 : ERROR_DISK_FULL );
						AS_RecordSyncFailure( file );
						return( -1 );
					}

					file->af_Packet.sp_Pkt.dp_Arg2 = (SIPTR)(
						(IPTR)file->af_Packet.sp_Pkt.dp_Arg2 + (ULONG)bytes );
					file->af_Packet.sp_Pkt.dp_Arg3 -= bytes;
					AS_ResendPacket( file );
					continue;
				}

				/* Clear the secondary result so a later call without a pending packet reports no error. */
				file->af_Packet.sp_Pkt.dp_Res2 = 0;

				return( bytes );
			}

			/* see if the user wants to try again... */
			if( ErrorReport( file->af_Packet.sp_Pkt.dp_Res2, REPORT_STREAM, (IPTR)file->af_File, NULL ) )
			{
				SetIoErr( file->af_Packet.sp_Pkt.dp_Res2 );
				return( -1 );
			}

			/* Keep the exact pending range, including a partial write. */
			AS_ResendPacket( file );
		}
	}

	/* last packet's error code, or 0 if packet was never sent */
	SetIoErr( file->af_Packet.sp_Pkt.dp_Res2 );

	return( file->af_Packet.sp_Pkt.dp_Res1 );
}
