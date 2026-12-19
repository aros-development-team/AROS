#include "async.h"


/* Requeue an unchanged packet, including its current transfer range.
 * Used after an I/O requester retry or a short ACTION_WRITE result.
 */
VOID
AS_ResendPacket( struct AsyncFile *file )
{
#ifdef ASIO_NOEXTERNALS
    struct ExecBase *SysBase = file->af_SysBase;
#endif

    file->af_Packet.sp_Pkt.dp_Port = &file->af_PacketPort;
    PutMsg( file->af_Handler, &file->af_Packet.sp_Msg );
    file->af_PacketPending = TRUE;
}

/* Start a new full-buffer packet. The length is restored because a
 * previous short write may have reduced dp_Arg3 for its own retry.
 */
VOID
AS_SendPacket( struct AsyncFile *file, APTR arg2 )
{
	file->af_Packet.sp_Pkt.dp_Arg2 = ( SIPTR ) arg2;
	file->af_Packet.sp_Pkt.dp_Arg3 = file->af_BufferSize;
	AS_ResendPacket( file );
}
