#pragma once
#define MEM_BLOCKSIZE 8L
#define MEM_BLOCKMASK (MEM_BLOCKSIZE - 1)
#define MEMF_CLEAR (1<<16)
#define MEMF_31BIT 0
#define MEMF_ANY 0
#define MEMF_PUBLIC 0
#ifndef MEMF_CHIP
#define MEMF_CHIP 2
#define MEMF_FAST 4
#endif
#define MEMF_LARGEST (1<<17)
#define MEMF_TOTAL (1<<19)
