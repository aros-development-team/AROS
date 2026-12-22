/* Things declared here do not depend on host OS includes */

struct HostInterface;

extern unsigned int SupervisorCount;
extern struct HostInterface *HostIFace;

unsigned int krnGetPageSize(void *libc);
int core_Start(void *libc);

/* Our own add-ons to KernelBase */
struct UnixKernelBase
{
    struct KernelBase kb;
    unsigned int      SupervisorCount;
};

#define UKB(base) ((struct UnixKernelBase *)base)

#ifdef AROS_LINUX_HOSTED_IPI
extern unsigned int hosted_cpu_local;
BOOL cpu_SetupLocalAccounting(void);
unsigned int *core_LocalSupervisor(void);
/* One GS-relative access each, for the reason in hosted_exec_state.h: tasks
 * ask too (KrnIsSuper()), and must not read another CPU's count. */
#include "hosted_exec_state.h"
#define SUPERVISOR_LOCAL HOSTED_CPU_SLOT(unsigned int, HOSTED_CPU_SUPERVISOR)
#define SUPERVISOR_COUNT(base) (__atomic_load_n(&hosted_cpu_local, __ATOMIC_ACQUIRE) ? \
    SUPERVISOR_LOCAL : UKB(base)->SupervisorCount)
#define SUPERVISOR_CHANGE(base, insn) do { \
    if (__atomic_load_n(&hosted_cpu_local, __ATOMIC_ACQUIRE)) \
        asm volatile(insn " %0" : "+m"(SUPERVISOR_LOCAL) : : "cc", "memory"); \
    else \
        asm volatile(insn " %0" : "+m"(UKB(base)->SupervisorCount) : : "cc", "memory"); \
} while (0)
#else
#define SUPERVISOR_COUNT(base) (UKB(base)->SupervisorCount)
#endif

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)

#define SUPERVISOR_ENTER SUPERVISOR_CHANGE(KernelBase, "incl")
#define SUPERVISOR_LEAVE SUPERVISOR_CHANGE(KernelBase, "decl")

#elif defined(AROS_NO_ATOMIC_OPERATIONS)

#define SUPERVISOR_ENTER SUPERVISOR_COUNT(KernelBase)++
#define SUPERVISOR_LEAVE SUPERVISOR_COUNT(KernelBase)--

#else

#define SUPERVISOR_ENTER AROS_ATOMIC_INC(SUPERVISOR_COUNT(KernelBase))
#define SUPERVISOR_LEAVE AROS_ATOMIC_DEC(SUPERVISOR_COUNT(KernelBase))

#endif
