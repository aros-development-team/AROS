#ifndef ASM_RISCV_CSR_H
#define ASM_RISCV_CSR_H

/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: riscv CSR numbers and fields, the names of the kernel's
          privilege mode and the interrupt mask, usable from both RV32
          and RV64 code, and from assembler (the C helpers are left out
          under __ASSEMBLER__). Only prefixed or upper-case names, so
          code outside the CPU support (exec) can include it; the
          barrier, wfi and csr_* helpers are in asm/riscv/cpu.h.
    Lang: english
*/

#include <aros/config.h>    /* __AROSPLATFORM_RISCV_MMODE__ */

#ifdef __cplusplus
extern "C" {
#endif

/*
 * sstatus fields. The FS and VS dirty-tracking fields drive lazy FPU and
 * vector context switching: the scheduler only saves the unit's state
 * when the field reads back as DIRTY, and traps on first use when it is
 * set to OFF. VS reads as a hardwired zero when the vector extension is
 * not implemented, which is also how its presence is detected at runtime.
 */
#define SSTATUS_SIE         0x00000002UL
#define SSTATUS_SPIE        0x00000020UL
#define SSTATUS_UBE         0x00000040UL
#define SSTATUS_SPP         0x00000100UL
#define SSTATUS_VS          0x00000600UL /* Vector unit state (V ext)   */
#define SSTATUS_VS_OFF      0x00000000UL
#define SSTATUS_VS_INITIAL  0x00000200UL
#define SSTATUS_VS_CLEAN    0x00000400UL
#define SSTATUS_VS_DIRTY    0x00000600UL
#define SSTATUS_FS          0x00006000UL /* FPU state                   */
#define SSTATUS_FS_OFF      0x00000000UL
#define SSTATUS_FS_INITIAL  0x00002000UL
#define SSTATUS_FS_CLEAN    0x00004000UL
#define SSTATUS_FS_DIRTY    0x00006000UL
#define SSTATUS_SUM         0x00040000UL
#define SSTATUS_MXR         0x00080000UL

/* sie interrupt-enable bits */
#define SIE_SSIE            0x00000002UL /* Supervisor software (IPI) */
#define SIE_STIE            0x00000020UL /* Supervisor timer          */
#define SIE_SEIE            0x00000200UL /* Supervisor external       */

/* sip interrupt-pending bits */
#define SIP_SSIP            0x00000002UL /* Supervisor software (IPI) */
#define SIP_STIP            0x00000020UL /* Supervisor timer          */

/* scause interrupt codes (with the top bit set) */
#define SCAUSE_IRQ_SSI      1
#define SCAUSE_IRQ_STI      5
#define SCAUSE_IRQ_SEI      9

/* mcause interrupt codes (with the top bit set) */
#define MCAUSE_IRQ_MSI      3
#define MCAUSE_IRQ_MTI      7
#define MCAUSE_IRQ_MEI      11

/* mstatus fields; FS and VS sit at the same bits as in sstatus */
#define MSTATUS_MIE         0x00000008UL
#define MSTATUS_MPIE        0x00000080UL
#define MSTATUS_MPP         0x00001800UL /* 3 = M-mode                  */

/* mie interrupt-enable bits */
#define MIE_MSIE            0x00000008UL /* Machine software (IPI)    */
#define MIE_MTIE            0x00000080UL /* Machine timer             */

/* mip interrupt-pending bits */
#define MIP_MTIP            0x00000080UL /* Machine timer             */

/*
 * The CSRs and bits of the privilege mode the kernel runs in, chosen at
 * build time: supervisor mode (under SBI firmware) unless the platform
 * defines __AROSPLATFORM_RISCV_MMODE__ in aros/config.h. Shared code
 * uses these names; the S and M sets above stay for code that is
 * specific to one mode.
 */
#if defined(__AROSPLATFORM_RISCV_MMODE__)
#define RV_CSR_STATUS           mstatus
#define RV_CSR_IE               mie
#define RV_CSR_IP               mip
#define RV_CSR_EPC              mepc
#define RV_CSR_CAUSE            mcause
#define RV_CSR_TVAL             mtval
#define RV_CSR_SCRATCH          mscratch
#define RV_TRAP_RET             mret
#define RV_STATUS_IE            MSTATUS_MIE
#define RV_STATUS_PIE           MSTATUS_MPIE
#define RV_STATUS_PP_KERNEL     MSTATUS_MPP
#define RV_IE_SOFT              MIE_MSIE
#define RV_IP_TIMER             MIP_MTIP
#define RV_IRQ_SOFT             MCAUSE_IRQ_MSI
#define RV_IRQ_TIMER            MCAUSE_IRQ_MTI
#define RV_IRQ_EXT              MCAUSE_IRQ_MEI
#else
#define RV_CSR_STATUS           sstatus
#define RV_CSR_IE               sie
#define RV_CSR_IP               sip
#define RV_CSR_EPC              sepc
#define RV_CSR_CAUSE            scause
#define RV_CSR_TVAL             stval
#define RV_CSR_SCRATCH          sscratch
#define RV_TRAP_RET             sret
#define RV_STATUS_IE            SSTATUS_SIE
#define RV_STATUS_PIE           SSTATUS_SPIE
#define RV_STATUS_PP_KERNEL     SSTATUS_SPP
#define RV_IE_SOFT              SIE_SSIE
#define RV_IP_TIMER             SIP_STIP
#define RV_IRQ_SOFT             SCAUSE_IRQ_SSI
#define RV_IRQ_TIMER            SCAUSE_IRQ_STI
#define RV_IRQ_EXT              SCAUSE_IRQ_SEI
#endif

/* The cause register's interrupt bit, its top bit in either mode */
#define RV_CAUSE_INTERRUPT      (1UL << (__riscv_xlen - 1))

/* FPU and vector state fields, the same in both modes */
#define RV_STATUS_VS            SSTATUS_VS
#define RV_STATUS_VS_INITIAL    SSTATUS_VS_INITIAL
#define RV_STATUS_FS            SSTATUS_FS
#define RV_STATUS_FS_INITIAL    SSTATUS_FS_INITIAL
#define RV_STATUS_FS_CLEAN      SSTATUS_FS_CLEAN
#define RV_STATUS_FS_DIRTY      SSTATUS_FS_DIRTY

/*
 * Vector extension CSR numbers. Numeric so they assemble without V in
 * the build's -march; accessing them traps unless the status VS field is
 * enabled.
 */
#define CSR_VSTART          0x008
#define CSR_VCSR            0x00F
#define CSR_VL              0xC20
#define CSR_VTYPE           0xC21
#define CSR_VLENB           0xC22

/* A CSR name or number (or a macro for one) as a string, for asm text */
#define __rv_csr_str(csr)   #csr
#define rv_csr_name(csr)    __rv_csr_str(csr)

#ifndef __ASSEMBLER__
/*
 * Mask interrupts on this hart and return whether they were enabled;
 * rv_intr_restore() enables them again only if they were, so the pair
 * nests. The IPI is an ordinary software interrupt, so this also holds
 * it off: there is no separate FIQ-like level as on ARM.
 */
static inline unsigned int rv_intr_disable(void)
{
    unsigned long __v = RV_STATUS_IE;
    asm volatile("csrrc %0, " rv_csr_name(RV_CSR_STATUS) ", %1"
                 : "=r"(__v) : "rK"(__v) : "memory");
    return (unsigned int)(__v & RV_STATUS_IE);
}

static inline void rv_intr_restore(unsigned int prev)
{
    if (prev)
        asm volatile("csrs " rv_csr_name(RV_CSR_STATUS) ", %0"
                     : : "rK"(RV_STATUS_IE) : "memory");
}
#endif /* !__ASSEMBLER__ */

#ifdef __cplusplus
}
#endif

#endif /* ASM_RISCV_CSR_H */
