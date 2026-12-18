/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/
#ifndef TEST_CHILD_IRQ_NATIVE_H
#define TEST_CHILD_IRQ_NATIVE_H

#include <exec/types.h>

struct IORequest;
struct Message;
struct MsgPort;
struct M68KEmuContext;
struct Task;

#ifdef __cplusplus
extern "C" {
#endif

extern struct Task *m68kemu_host_task;
BYTE AllocSignal(LONG requested);
ULONG Wait(ULONG sigs);
void Signal(struct Task *task, ULONG sigs);
ULONG SetSignal(ULONG signals, ULONG mask);
void Delay(ULONG ticks);
struct MsgPort *CreateMsgPort(void);
void DeleteMsgPort(struct MsgPort *port);
struct IORequest *CreateIORequest(struct MsgPort *port, ULONG size);
void DeleteIORequest(struct IORequest *io);
LONG OpenDevice(CONST_STRPTR name, ULONG unit, struct IORequest *io, ULONG flags);
void CloseDevice(struct IORequest *io);
struct IORequest *CheckIO(struct IORequest *io);
void AbortIO(struct IORequest *io);
LONG WaitIO(struct IORequest *io);
void SendIO(struct IORequest *io);
LONG DoIO(struct IORequest *io);
struct Message *GetMsg(struct MsgPort *port);

IPTR child_irq_wait_thunk(struct M68KEmuContext *ctx, void *cpu);
IPTR child_irq_delay_thunk(struct M68KEmuContext *ctx, void *cpu);
IPTR child_irq_waitblit_thunk(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_OpenDevice(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_CloseDevice(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_DoIO(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_SendIO(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_AbortIO(struct M68KEmuContext *ctx, void *cpu);
IPTR m68k_WaitIO(struct M68KEmuContext *ctx, void *cpu);

#ifdef __cplusplus
}
#endif
#endif
