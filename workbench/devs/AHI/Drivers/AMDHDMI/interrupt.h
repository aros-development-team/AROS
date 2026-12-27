#ifndef AHI_Drivers_AMDHDMI_interrupt_h
#define AHI_Drivers_AMDHDMI_interrupt_h

#include <config.h>

#include "DriverData.h"

#ifdef __AMIGAOS4__
void PlaybackInterrupt(struct ExceptionContext *pContext, struct ExecBase *SysBase, struct AMDHDMIChip *dd);
#else
void PlaybackInterrupt(struct AMDHDMIChip *dd);
#endif

#endif /* AHI_Drivers_AMDHDMI_interrupt_h */
