/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    m68kemu_offsets.h — Named constants for m68k struct offsets, opcodes,
    and hardware constants used throughout the m68kemu codebase.

    Values are sourced from m68k_offsets.txt (generated from m68k struct
    definitions) and verified against the actual usage in the code.
*/
#ifndef M68KEMU_OFFSETS_H
#define M68KEMU_OFFSETS_H

/* ── M68K struct sizes ───────────────────────────────────────────── */

#define M68K_SIZEOF_TASK            92
#define M68K_SIZEOF_PROCESS         228
#define M68K_SIZEOF_CLI             64
#define M68K_SIZEOF_WINDOW          136  /* Window struct from offsets.txt */
#define M68K_SIZEOF_WINDOW_SHADOW   152  /* Shadow allocation (extra fields) */
#define M68K_WIN_FLAGS_SYNC         148  /* Flags as the emulator last wrote them to the shadow */
#define M68K_SIZEOF_SCREEN          346
#define M68K_SIZEOF_MSGPORT         34
#define M68K_SIZEOF_MESSAGE         20
#define M68K_SIZEOF_FILEHANDLE      44
#define M68K_SIZEOF_DOSPACKET       48
#define M68K_SIZEOF_RASTPORT        100
#define M68K_SIZEOF_LIBRARY         34
#define M68K_SIZEOF_EXECBASE        632
#define M68K_SIZEOF_INTUITEXT       20
#define M68K_SIZEOF_NEWWINDOW       48
#define M68K_SIZEOF_NEWSCREEN       32
#define M68K_SIZEOF_TEXTATTR        8
#define M68K_SIZEOF_FILEINFOBLK     260
#define M68K_SIZEOF_INTUIMESSAGE    52
#define M68K_SIZEOF_NODE            14
#define M68K_SIZEOF_RESIDENT        26

/* 68k FileHandle and DosPacket fields used for file I/O packets. */
#define M68K_FH_PORT                 4
#define M68K_FH_TYPE                 8
#define M68K_FH_ARG1                36
#define M68K_DP_LINK                 0
#define M68K_DP_PORT                 4
#define M68K_DP_TYPE                 8
#define M68K_DP_RES1                12
#define M68K_DP_RES2                16
#define M68K_DP_ARG1                20
#define M68K_DP_ARG2                24
#define M68K_DP_ARG3                28

/* ── Task struct offsets (m68k) ──────────────────────────────────── */

#define M68K_TASK_TYPE              8
#define M68K_TASK_PRI               9
#define M68K_TASK_NAME              10
#define M68K_TC_SPREG               54
#define M68K_TC_SPLOWER             58
#define M68K_TC_SPUPPER             62
#define M68K_TC_MEMENTRY            74
/* The program owns these fields in its Task shadow. The native
   tc_TrapAlloc and tc_TrapAble share storage with the ETask pointer. */
#define M68K_TC_TRAPALLOC           34
#define M68K_TC_TRAPABLE            36
#define M68K_TC_TRAPDATA            46
#define M68K_TC_TRAPCODE            50
/* The 68k and native tc_UserData belong to their respective tasks. */
#define M68K_TC_USERDATA            88
#define M68K_DEFAULT_TRAPALLOC      0x8000  /* TRAP #15 starts allocated */

/* ── Process struct offsets (m68k) ───────────────────────────────── */

#define M68K_PR_SEGLIST             128
#define M68K_PR_STACKSIZE           132
#define M68K_PR_STACKBASE           144
#define M68K_PR_CURRENTDIR          152
#define M68K_PR_CIS                 156
#define M68K_PR_COS                 160
#define M68K_PR_CES                 224
#define M68K_PR_CLI                 172
#define M68K_PR_WINDOWPTR           184
#define M68K_PR_MSGPORT             92
#define M68K_PR_ARGUMENTS           204
#define M68K_PR_PAD                 126

/* ── CLI struct offsets (m68k) ───────────────────────────────────── */

#define M68K_CLI_COMMANDNAME        16
#define M68K_CLI_DEFAULTSTACK       52
#define M68K_CLI_MODULE             60

/* ── ExecBase offsets (m68k) ─────────────────────────────────────── */

#define M68K_EXECBASE_LIBVERSION    20
#define M68K_EXECBASE_LIBREVISION   22
#define M68K_EXECBASE_THISTASK      276
#define M68K_EXECBASE_IDLECOUNT     280
#define M68K_EXECBASE_DISPCOUNT     284
#define M68K_EXECBASE_QUANTUM       288
#define M68K_EXECBASE_ELAPSED       290
#define M68K_EXECBASE_SYSFLAGS      292
#define M68K_EXECBASE_IDNESTCNT     294
#define M68K_EXECBASE_TDNESTCNT     295
#define M68K_EXECBASE_ATTNFLAGS     296
#define M68K_EXECBASE_ATTNRESCHED   298
#define M68K_EXECBASE_TASKTRAPCODE  304
#define M68K_EXECBASE_TASKTRAPALLOC 320

/* ExecBase embedded list offsets (m68k) */
#define M68K_EXECBASE_MEMLIST       322
#define M68K_EXECBASE_RESOURCELIST  336
#define M68K_EXECBASE_DEVICELIST    350
#define M68K_EXECBASE_INTRLIST      364
#define M68K_EXECBASE_LIBLIST       378
#define M68K_EXECBASE_PORTLIST      392
#define M68K_EXECBASE_TASKREADY     406
#define M68K_EXECBASE_TASKWAIT      420
#define M68K_EXECBASE_SEMAPHORELIST 532

/* ── Library struct offsets (m68k) ───────────────────────────────── */

#define M68K_LIB_LNNAME            10
#define M68K_LIB_FLAGS             14
#define M68K_LIB_NEGSIZE           16
#define M68K_LIB_POSSIZE           18
#define M68K_LIB_VERSION           20
#define M68K_LIB_REVISION          22
#define M68K_LIB_SUM               28

/* GfxBase offsets (m68k) */
#define M68K_GB_DEFAULTFONT        154
#define M68K_GB_CHIPREVBITS0       236

/* ── NewWindow struct offsets (m68k) ─────────────────────────────── */

#define M68K_NW_LEFTEDGE            0
#define M68K_NW_TOPEDGE             2
#define M68K_NW_WIDTH               4
#define M68K_NW_HEIGHT              6
#define M68K_NW_DETAILPEN           8
#define M68K_NW_BLOCKPEN            9
#define M68K_NW_IDCMPFLAGS          10
#define M68K_NW_FLAGS               14
#define M68K_NW_FIRSTGADGET         18
#define M68K_NW_CHECKMARK           22
#define M68K_NW_TITLE               26
#define M68K_NW_SCREEN              30
#define M68K_NW_MINWIDTH            38
#define M68K_NW_MINHEIGHT           40
#define M68K_NW_MAXWIDTH            42
#define M68K_NW_MAXHEIGHT           44

/* ── Window struct offsets (m68k) ────────────────────────────────── */

#define M68K_WIN_LEFTEDGE           4
#define M68K_WIN_TOPEDGE            6
#define M68K_WIN_WIDTH              8
#define M68K_WIN_HEIGHT             10
#define M68K_WIN_MOUSEY             12
#define M68K_WIN_MOUSEX             14
#define M68K_WIN_MINWIDTH           16
#define M68K_WIN_MINHEIGHT          18
#define M68K_WIN_MAXWIDTH           20
#define M68K_WIN_MAXHEIGHT          22
#define M68K_SCR_MOUSEY             16
#define M68K_SCR_MOUSEX             18
#define M68K_IB_ACTIVEWINDOW        52
#define M68K_IB_MOUSEY              68
#define M68K_IB_MOUSEX              70
#define M68K_WIN_FLAGS              24
#define M68K_WIN_MENUSTRIP          28
#define M68K_WIN_TITLE              32
#define M68K_WIN_REQCOUNT           44
#define M68K_WIN_FIRSTGADGET        62
#define M68K_WIN_WSCREEN            46
#define M68K_WIN_RPORT              50
#define M68K_WIN_IDCMPFLAGS         82
#define M68K_WIN_USERPORT           86
#define M68K_WIN_BORDERLEFT         54
#define M68K_WIN_BORDERTOP          55
#define M68K_WIN_BORDERRIGHT        56
#define M68K_WIN_BORDERBOTTOM       57
#define M68K_WIN_PTRHEIGHT          78
#define M68K_WIN_PTRWIDTH           79
#define M68K_WIN_XOFFSET            80
#define M68K_WIN_YOFFSET            81
#define M68K_WIN_DETAILPEN          98
#define M68K_WIN_BLOCKPEN           99
#define M68K_WIN_GZZMOUSEX          108
#define M68K_WIN_GZZMOUSEY          110
#define M68K_WIN_GZZWIDTH           112
#define M68K_WIN_GZZHEIGHT          114
#define M68K_WIN_WLAYER             124
#define M68K_WIN_MOREFLAGS          132
/* AmigaOS 3 hires window borders, what 68k programs size their windows by */
#define M68K_CLASSIC_WBORTOP        2
#define M68K_CLASSIC_WBORLEFT       4
#define M68K_CLASSIC_WBORRIGHT      4
#define M68K_CLASSIC_WBORBOTTOM     2
#define M68K_CLASSIC_SIZEWIDTH      18      /* hires sizing gadget */
#define M68K_CLASSIC_SIZEHEIGHT     10
#define M68K_RP_LAYER               0
#define M68K_RP_AREAPTRN            8
#define M68K_RP_TMPRAS              12
#define M68K_RP_AREAINFO            16
#define M68K_RP_AREAPTSZ            29
#define M68K_LAYER_RP               12
#define M68K_LAYER_BOUNDS           16
#define M68K_SIZEOF_LAYER_SHADOW    160

/* ── NewScreen struct offsets (m68k) ─────────────────────────────── */

#define M68K_NS_LEFTEDGE            0
#define M68K_NS_TOPEDGE             2
#define M68K_NS_WIDTH               4
#define M68K_NS_HEIGHT              6
#define M68K_NS_DEPTH               8
#define M68K_NS_DETAILPEN           10
#define M68K_NS_BLOCKPEN            11
#define M68K_NS_VIEWMODES           12
#define M68K_NS_TYPE                14
#define M68K_NS_FONT                16
#define M68K_NS_DEFAULTTITLE        20
#define M68K_NS_CUSTOMBITMAP        28

/* ── Screen struct offsets (m68k) ────────────────────────────────── */

#define M68K_SCR_LEFTEDGE           8
#define M68K_SCR_TOPEDGE            10
#define M68K_SCR_WIDTH              12
#define M68K_SCR_HEIGHT             14
#define M68K_SCR_FLAGS              20
#define M68K_SCR_TITLE              22
#define M68K_SCR_VIEWPORT           44
#define M68K_SCR_RASTPORT           84
#define M68K_SCR_LAYERINFO          224
#define M68K_SCR_BITMAP            184

/* ── IntuiText struct offsets (m68k) ─────────────────────────────── */

#define M68K_IT_FRONTPEN            0
#define M68K_IT_BACKPEN             1
#define M68K_IT_DRAWMODE            2
#define M68K_IT_LEFTEDGE            4
#define M68K_IT_TOPEDGE             6
#define M68K_IT_ITEXTFONT           8
#define M68K_IT_ITEXT               12
#define M68K_IT_NEXTTEXT            16

/* ── FileInfoBlock offsets (m68k) ────────────────────────────────── */

#define M68K_FIB_DISKKEY            0
#define M68K_FIB_DIRENTRYTYPE       4
#define M68K_FIB_FILENAME           8
#define M68K_FIB_FILENAME_SIZE      108
#define M68K_FIB_PROTECTION         116
#define M68K_FIB_ENTRYTYPE          120
#define M68K_FIB_SIZE               124
#define M68K_FIB_NUMBLOCKS          128
#define M68K_FIB_DATE_DAYS          132
#define M68K_FIB_DATE_MINUTE        136
#define M68K_FIB_DATE_TICK          140
#define M68K_FIB_COMMENT            144
#define M68K_FIB_COMMENT_SIZE       80
#define M68K_FIB_OWNERUID           224
#define M68K_FIB_OWNERGID           226

/* ── IntuiMessage offsets (m68k) ─────────────────────────────────── */

#define M68K_IMSG_IDCMPWINDOW       44

/* ── TextAttr offsets (m68k) ─────────────────────────────────────── */

#define M68K_TA_NAME                0
#define M68K_TA_YSIZE               4
#define M68K_TA_STYLE               6
#define M68K_TA_FLAGS               7

/* ── Resident struct offsets (m68k) ──────────────────────────────── */

#define M68K_RT_MATCHWORD           0
#define M68K_RT_MATCHTAG            2
#define M68K_RT_ENDSKIP             6
#define M68K_RT_FLAGS               10
#define M68K_RT_VERSION             11
#define M68K_RT_TYPE                12
#define M68K_RT_PRI                 13
#define M68K_RT_NAME                14
#define M68K_RT_IDSTRING            18
#define M68K_RT_INIT                22

/* ── RTF_AUTOINIT init table offsets ─────────────────────────────── */

#define M68K_AUTOINIT_DATASIZE      0
#define M68K_AUTOINIT_FUNCTABLE     4
#define M68K_AUTOINIT_DATAINIT      8
#define M68K_AUTOINIT_INITFUNC      12

/* ── M68K opcodes ────────────────────────────────────────────────── */

#define M68K_OP_ALINE               0xA000
#define M68K_OP_NOP                 0x4E71
#define M68K_OP_RTE                 0x4E73
#define M68K_OP_STOP                0x4E72
#define M68K_OP_JMP_ABS_L           0x4EF9
#define M68K_OP_ADDQ8_SP            0x508F  /* ADDQ.L #8,SP */
#define M68K_OP_JMP_A5              0x4ED5  /* JMP (A5) */

/* ── RTC (Resident Tag) constants ────────────────────────────────── */

#define M68K_RTC_MATCHWORD          0x4AFC
#define M68K_RTF_AUTOINIT           (1 << 7)

/* ── PAL timing constants ────────────────────────────────────────── */

#define PAL_CLOCKS_PER_LINE         227
#define PAL_LINES_PER_FRAME         313

/* ── Custom chip constants ───────────────────────────────────────── */

#define CUSTOM_BASE                 0x00DFF000
#define CUSTOM_MASK                 0xFFFFF000u
#define POTGOR_DEFAULT              0x5500

/* ── Heap constants ──────────────────────────────────────────────── */

/* struct MemHeader */
#define M68K_MH_ATTRIBUTES          14
#define M68K_MH_FIRST               16
#define M68K_MH_LOWER               20
#define M68K_MH_UPPER               24
#define M68K_MH_FREE                28
#define M68K_SIZEOF_MEMHEADER       32

#define M68KEMU_HEAP_HDR            8   /* heap block header size */
#define M68KEMU_HEAP_MIN_SPLIT      16  /* minimum remainder to split */

/* ── Jump table slot size ────────────────────────────────────────── */

#define M68K_JT_SLOT_SIZE           6   /* ALINE(2) + NOP(2) + NOP(2) or JMP(2) + addr(4) */

/* ── Hunk type constants ─────────────────────────────────────────── */

#include <dos/doshunks.h>

#define HUNK_TYPE_MASK              0x3FFFFFFF

/* ── Function table terminator ───────────────────────────────────── */

#define M68K_FUNCTABLE_END          0xFFFFFFFF
#define M68K_MAX_VECTORS            8191   /* 49146 bytes of vectors fit in lib_NegSize */
#define M68K_REOPEN_BYTES           30      /* the loader's reopen code of one 68k library */
/* exec's empty vector on m68k (aros/cpu.h): an odd address, ORed with the
   vector's number shifted left by 8, so that a call of it stops at once */
#define M68K_EMPTY_VECTOR           0xC0ED0001

/* ── LINEA exception vector ──────────────────────────────────────── */

#define M68K_VEC_LINEA              0x28  /* vector 10 * 4 */

/* AttnFlags in the 68k ExecBase */

#define M68K_ATTNFLAGS_LC040       0x000F   /* AFF_68010 through AFF_68040 */
#define M68K_ATTNFLAGS_040FPU      0x007F   /* also AFF_68881, AFF_68882 and AFF_FPU40 */

#endif /* M68KEMU_OFFSETS_H */

/* struct StringInfo */
#define M68K_SI_BUFFER              0
#define M68K_SI_UNDOBUFFER          4
#define M68K_SI_BUFFERPOS           8
#define M68K_SI_MAXCHARS            10
#define M68K_SI_DISPPOS             12
#define M68K_SI_UNDOPOS             14
#define M68K_SI_NUMCHARS            16
#define M68K_SI_DISPCOUNT           18
#define M68K_SI_CLEFT               20
#define M68K_SI_CTOP                22
#define M68K_SI_LONGINT             28
#define M68K_SIZEOF_STRINGINFO      36
