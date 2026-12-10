/*
 * ntfs.handler - New Technology FileSystem handler
 *
 * Copyright (C) 2012-2026 The AROS Development Team
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 */

#ifndef NTFS_FS_H
#define NTFS_FS_H

//#define DEBUG 1

#define DEBUG_DIRENTRY      0
#define DEBUG_FILE          0
#define DEBUG_DUMP          0
#define DEBUG_LOCK          0
#define DEBUG_NAMES         0
#define DEBUG_NOTIFY        0
#define DEBUG_OPS           0
#define DEBUG_PACKETS       0
#define DEBUG_CACHESTATS    0
#define DEBUG_MISC          0

#include <aros/libcall.h>
#include <devices/trackdisk.h>
#include <dos/filesystemids.h>

#include "ntfs_struct.h"
#include "ntfs_constants.h"
#include "ntfs_journal_disk.h"
#include "ntfs_log_write.h"
#include "cache.h"

/* General metadata writes are still disabled. */
#define NTFS_NO_METADATA_WRITES

/* NTFS reserves the first 16 MFT records for metadata. */
#define MFT_FIRST_USER_RECORD 16

struct Globals *NTFSGlobals(void);
#define glob (NTFSGlobals())
#define DOSBase (glob->dos_base)
#define UtilityBase (glob->utility_base)

/* Filesystem structures */
#if !defined(ID_NTFS_DISK)
#define ID_NTFS_DISK 		0x4E544653UL
#endif

#define ACTION_VOLUME_ADD 	16000
#define ACTION_VOLUME_REMOVE 	16001

#define DEF_POOL_SIZE 		65536
#define DEF_POOL_THRESHOLD 	DEF_POOL_SIZE
#define DEF_BUFF_LINES		128
#define DEF_READ_AHEAD 		16*1024

#define SECTORSIZE_SHIFT 	9

#define RLEFLAG_SPARSE		(1 << 1)

struct NTFSMFTAttr
{
    struct MFTAttr 		*emft_buf;
    struct MFTAttr 		*edat_buf;
    struct MFTAttr 		*attr_cur;
    struct MFTAttr 		*attr_nxt;
    struct MFTAttr 		*attr_end;
    struct NTFSMFTEntry 	*mft;
    UBYTE 			flags;
};

struct NTFSMFTEntry
{
    struct FSData 		*data;
    APTR 			cblock;			/* Current block from the cache */
    UBYTE 			*cbuf;			/* Current data buffer (from cache) */
    UBYTE 			*buf;			/* MFT Entry Buffer */
    UQUAD 			size;
    UQUAD 			mftrec_no;
    struct NTFSMFTAttr 		attr;
    UBYTE 			buf_filled;
    UWORD                       indexed_sequence;
    UQUAD                       index_vcn; /* All ones for a resident key. */
};

struct NTFSRunLstEntry
{
    struct NTFSMFTAttr 		*attr;
    UBYTE 			*mappingpair;
    UBYTE                   *mappingend; /* End of the enclosing attribute */
    UQUAD 			target_vcn;
    UQUAD 			curr_vcn;
    UQUAD 			next_vcn;
    UQUAD 			curr_lcn;
    UBYTE 			flags;
 };

/* A handle on something, file or directory */
struct IOHandle {
    struct FSData      		*data;            	/* Filesystem data */
    UQUAD               	first_cluster;  	/* First cluster of this file */
    struct NTFSMFTEntry 	mft;
    UBYTE			*bitmap;
    UQUAD			bitmap_len;
};

struct ListedName {
    UQUAD reference;
    UQUAD instance;
};

/* A handle on a directory */
struct DirHandle {
    struct IOHandle		ioh;
    UBYTE			*idx_root;
    UBYTE			*idx_root_buf;
    ULONG               idx_root_len;
    struct NTFSMFTAttr		idx_attr;
    ULONG               	cur_no;			/* Last entry returned, for GetNextDirEntry */
    BOOL                index_stale;
    UBYTE              *listed_records;
    ULONG               listed_bytes;
    struct ListedName  *listed_names;
    ULONG               listed_name_count;
    ULONG               listed_name_limit;
    BOOL                listing_reordered;
};

struct Index_Key {
    UBYTE 			*indx;
    UBYTE			*bitmap;
    UBYTE			*pos;			/* Byte offset within index record that the entry came from */
    const UBYTE         *name;              /* UTF-16LE name of the returned key */
    UBYTE               name_length;
    ULONG               	current;		/* Index no. of this entry */
    UQUAD			i;
    UWORD 			v;
};

/* Single directory entry */
/* Name lookups can consume a DOS alias without giving it a listing ordinal. */
struct NTFSNameLookup {
    const UBYTE *name;
    ULONG length;
    BOOL utf16;
    BOOL by_reference;
    BOOL ambiguous_alias;
    UQUAD alias_reference;
    const UBYTE *alias_name;
    ULONG alias_units;
    BOOL count_alias_targets;
    ULONG alias_targets;
};

struct DirEntry {
    struct FSData      		*data;			/* Filesystem data */
    struct Index_Key		*key;
    struct NTFSMFTEntry		*entry;
    char			*entryname;
    ULONG			entrytype;
    ULONG                   reparse_tag;
    ULONG			no;
    UQUAD               	cluster;		/* Cluster the containing directory starts at */
};

struct GlobalLock;

struct ExtFileLock {
    /* struct FileLock */
    BPTR                	fl_Link;
    IPTR                	fl_Key;
    LONG                	fl_Access;
    struct MsgPort 		*fl_Task;
    BPTR                	fl_Volume;

    ULONG               	magic;			/* We set this to ID_NTFS_DISK so we can tell
							    our locks from those of other filesystems */

    struct FSData      		*data;			/* Pointer to data, for unlocking when volume is removed */
    struct GlobalLock   	*gl;			/* Pointer to the global lock for this file */
    struct MinNode      	node;			/* Node in the list of locks attached to the global lock */

    struct DirHandle    	*dir;			/* Handle for reads and writes */
    struct DirEntry    		*entry;			/* Handle for reads and writes */
    UQUAD               	pos;			/* Current seek position within the file */

    BOOL                        can_overwrite;
    BOOL                        recheck_overwrite;
    BOOL                	do_notify;		/* If set, send notification on file close (ACTION_END) */
};

struct GlobalLock {
    struct MinNode      node;

    UQUAD               dir_cluster;    		/* First cluster of the directory we're in */
    ULONG               dir_entry;      		/* This is our dir entry within dir_cluster */

    LONG                access;         		/* Access mode, shared or exclusive */

    UQUAD               first_cluster;  		/* First data cluster */

    ULONG               attr;           		/* File attributes, from the dir entry */
    ULONG               protection;
    UQUAD               size;           		/* File size, from the dir entry */

    char                name[256];              /* Bounded copy for Examine */

    struct MinList      locks;          		/* List of ExtFileLocks opened on this file */
};

/* A node in the list of notification requests */
struct NotifyNode {
    struct MinNode          node;

    struct GlobalLock       *gl;        		/* Pointer to global lock if this file is
							    locked. If it's not, this is NULL */

    UQUAD                    record;     /* MFT record resolved at registration */
    struct NotifyRequest    *nr;        		/* The request that DOS passed us */
};

struct VolumeInfo {
    struct MinList	locks;           		/* Global locks */
    struct MinList	notifies;
    APTR		mem_pool;
    struct GlobalLock	root_lock;
};

struct VolumeIdentity {
    UBYTE               name[128];     			/* BCPL string */
    struct DateStamp    create_time;
};

struct DataRun {
    UQUAD lcn;
    UQUAD clusters;
};

struct NTFSCompressionCache {
    UQUAD record;
    UQUAD vcn;
    UWORD sequence;
    UWORD instance;
    BOOL valid;
    UBYTE data[];
};

struct FSData {
    struct Node			node;
    struct DosList		*doslist;

    struct VolumeInfo		*info;

    struct cache		*cache;
    UQUAD			first_device_sector;
    BOOL                        needs_update;
    BOOL                        overwrite;
    ULONG                       media_change;
    BOOL                        write_media_checked;

    UQUAD                       journal_sector;
    UQUAD                       journal_serial;
    UQUAD                       journal_home[JOURNAL_PAGES];
    UQUAD                       journal_limit[JOURNAL_PAGES];  /* Exclusive sector limits in v5 */
    struct DataRun             *journal_mft_runs;
    ULONG                       journal_mft_run_count;
    ULONG                       journal_mft_records;
    UQUAD                       journal_data_first;
    UQUAD                       journal_mirror;
    UQUAD                       upcase_sector;
    BOOL                        ascii_upcase;
    UQUAD                       journal_root_reserved;
    ULONG                       journal_reclaimed_bitmap;
    ULONG                       journal_units;
    BOOL                        timestamps;
    BOOL                        utf8_names;
    BOOL                        native_logging;
    struct NTFSNativeWriteState native_write_state;
    BOOL                        journal_failed;

    ULONG			sectorsize;
    ULONG			sectorsize_bits;

    ULONG			cluster_sectors;
    ULONG			clustersize;
    ULONG			clustersize_bits;
    ULONG			cluster_sectors_bits;

    struct NTFSMFTEntry		mft;    		/* Handle for $MFT access */
    struct NTFSMFTEntry		bmmft;  		/* Handle for $Bitmap access */
    struct NTFSMFTEntry		logmft; 		/* Handle for $LogFile access */
    struct NTFSMFTEntry		secmft; 		/* Handle for $Secure access */

    ULONG			idx_size;
    ULONG			mft_size;
    UQUAD			mft_start;
    UQUAD                       mft_mirror_sector;

    UQUAD                       serial;

    struct VolumeIdentity	volume;

    UQUAD			total_sectors;
    UQUAD			used_sectors;
    struct NTFSCompressionCache *compressed;
    struct NTFSLogReplay        *native_replay;
};

struct Globals {
    struct DosLibrary *dos_base;
    struct Library *utility_base;
    struct DiskChangeData *disk_change;

    /* mem/task */
    struct Task *ourtask;
    struct MsgPort *ourport;
    APTR mempool;

    struct MsgPort *notifyport;

    /* fs */
    struct DosList *devnode;
    struct FileSysStartupMsg *fssm;
    LONG quit;
    struct DosPacket *death_packet;
    BOOL autodetect;

    /* io */
    struct IOExtTD *diskioreq;
    struct IOExtTD *diskchgreq;
    struct MsgPort *diskport;
    ULONG diskchgsig_bit;
    struct timerequest *timereq;
    struct MsgPort *timerport;
    ULONG last_num;    /* Last block number that was outside boundaries */
    UWORD readcmd;
    UWORD writecmd;
    char timer_active;
    char restart_timer;

    /* volumes */
    struct FSData *data;    /* Current data */
    struct MinList sblist;   /* SBs with outstanding locks or notifies */

    /* disk status */
    LONG disk_inserted;
    LONG disk_inhibited;

    /* Character sets translation */
    UBYTE from_unicode[65536];
    UWORD to_unicode[256];
};

/* New definitions as we refactor the code */

#define RESET_HANDLE(ioh)                                          \
    do {                                                           \
        if ((ioh)->mft.cblock != NULL) {                           \
            Cache_FreeBlock((ioh)->data->cache, (ioh)->mft.cblock);\
            (ioh)->mft.cblock = NULL;                              \
            (ioh)->mft.cbuf = NULL;                                \
        }                                                          \
    } while (0)

#define RESET_DIRHANDLE(dh)         \
    do {                            \
        RESET_HANDLE(&((dh)->ioh)); \
        (dh)->cur_no = -1;          \
    } while(0)

#define LOCKFROMNODE(A) \
    ((struct ExtFileLock *) \
    (((BYTE *)(A)) - (IPTR)&((struct ExtFileLock *)NULL)->node))

#define INIT_MFTATTRIB(attrib, mftentry) \
    do { \
        struct NTFSMFTAttr *tmpattr = (struct NTFSMFTAttr *)(attrib); \
        tmpattr->mft = (mftentry);   \
        tmpattr->flags = (tmpattr->mft == &tmpattr->mft->data->mft) ? AF_MMFT : 0;   \
        tmpattr->attr_nxt = (struct MFTAttr *)(tmpattr->mft->buf + AROS_LE2WORD(*((UWORD *)(tmpattr->mft->buf + MFT_RECORD_ATTRS_OFFSET))));   \
        tmpattr->attr_end = tmpattr->emft_buf = tmpattr->edat_buf = NULL; \
    } while(0)

#endif /* NTFS_FS_H */
