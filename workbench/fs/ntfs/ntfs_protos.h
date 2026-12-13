/*
 * ntfs.handler - New Technology FileSystem handler
 *
 * Copyright (C) 2012 The AROS Development Team
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 *
 * $Id $
 */

#ifndef NTFS_PROTOS_H
#define NTFS_PROTOS_H

/* disk.c */
void ProcessDiskChange (void);
void DoDiskInsert();
BOOL AttemptDestroyVolume(struct FSData *);
void DoDiskRemove();
void SendVolumePacket(struct DosList *, ULONG);

LONG InitDiskHandler(struct FileSysStartupMsg *);
void CleanupDiskHandler(void);
BOOL MountControlIs(const char *);
BOOL ProbeWriteMedia(struct FSData *);
LONG NTFSPartitionRange(struct FSData *, UQUAD *);
LONG FormatPartitionNTFS(const UBYTE *, ULONG);
ULONG ReadJournalTail(struct FSData *, ULONG unit, UBYTE *);
ULONG AccessJournalBlock(struct FSData *, BOOL, UQUAD, UBYTE *);
ULONG WriteValidatedJournalHome(struct FSData *, UQUAD, UBYTE *);
BOOL JournalIndexSector(struct FSData *, ULONG, UQUAD, UQUAD *, UQUAD *);
BOOL JournalDataCluster(const struct FSData *, UQUAD lcn);
BOOL JournalMFTExtentOverlap(const struct FSData *, UQUAD lcn, UQUAD clusters);
UQUAD JournalMFTRecordSector(const struct FSData *, UQUAD number);
BOOL JournalMFTPage(const struct FSData *, UQUAD sector, UQUAD *number);
ULONG WriteJournalDataCluster(struct FSData *, UQUAD lcn, UBYTE *);
BOOL FlushJournalDevice(struct FSData *);
struct NTFSNativeCompressedChange;
LONG CommitNativeCompressed(struct NTFSMFTEntry *, const struct NTFSNativeCompressedChange *, const UBYTE *);
LONG ResizeNativeCompressed(struct NTFSMFTEntry *, UQUAD);
LONG WriteNativeCompressed(struct NTFSMFTEntry *, UQUAD, const UBYTE *, ULONG, ULONG *);
LONG WriteNativeData(struct NTFSMFTEntry *, UQUAD, const UBYTE *, ULONG);
LONG ResizeNativeData(struct NTFSMFTEntry *, UQUAD);
LONG SetNativeDOSMetadata(struct NTFSMFTEntry *, const UBYTE *, ULONG, ULONG, UBYTE *, BOOL *);
LONG SetNativeProtection(struct NTFSMFTEntry *, ULONG, UBYTE *, BOOL *);
LONG SetNativeFileDate(struct NTFSMFTEntry *, UQUAD, UBYTE *, BOOL *);
BOOL CheckWriteMedia(struct FSData *);
LONG FlushVolume(BOOL discard_stale);
void UpdateDisk(void);
void Probe_64bit_support(void);
BOOL NTFSReadChangeNumber(ULONG *);
LONG MountNativeLogRecovery(struct FSData *, UQUAD partition_sectors, ULONG initial_change);
struct NTFSLogSource;
BOOL CheckNativeLogClean(struct FSData *, const struct NTFSLogSource *, BOOL);
ULONG AccessDisk(struct FSData *, BOOL, UQUAD, ULONG, UBYTE *);

/* info.c */
void FillDiskInfo (struct InfoData *);
 
/* packet.c */
void ProcessPackets(void);
void ReplyPacket(struct DosPacket *);

/* direntry.c */
LONG InitDirHandle(struct FSData *, struct DirHandle *, BOOL);
LONG ReleaseDirHandle(struct DirHandle *);

void ReleaseDirEntry(const struct DirHandle *, struct DirEntry *);
LONG UpdateListedLink(struct DirHandle *, UQUAD, struct ListedName, BOOL);
BOOL GetIndexNameInstance(const struct DirHandle *, const struct DirEntry *, UQUAD *);
LONG ResolveNativeDOSAlias(const struct DirHandle *, struct NTFSNameLookup *, UBYTE *);
LONG GetDirEntry(struct DirHandle *, ULONG, struct DirEntry *);
LONG GetNextDirEntry(struct DirHandle *, struct DirEntry *, BOOL);
LONG GetDirEntryByCluster(struct DirHandle *, UQUAD, struct DirEntry *);

LONG GetDirEntryByPath(struct DirHandle *, STRPTR, ULONG, struct DirEntry *, BOOL);
LONG ReadDirEntryLink(struct DirHandle *, CONST_STRPTR, ULONG, STRPTR, ULONG, LONG *);

LONG GetDirectoryEntry(struct FSData *, UQUAD, struct DirEntry *);

LONG UpdateDirEntry(struct DirEntry *);

LONG FillDirEntryFIB(struct DirEntry *, struct FileInfoBlock *);
LONG FillFIB(struct ExtFileLock *, struct FileInfoBlock *);

/* names.c */
LONG SetDirEntryName(struct DirEntry *, STRPTR, ULONG);

/* ntfs.c */
LONG RefreshMFT(struct FSData *, BOOL);
LONG ReadBootSector (struct FSData *);
void FreeBootSector(struct FSData *);
ULONG NTFSRestoreRecord(void *record, ULONG bytes, const char *magic);
ULONG NTFSProtectRecord(void *record, void *disk_record, ULONG bytes, const char *magic);
IPTR InitMFTEntry(struct NTFSMFTEntry *, ULONG);
IPTR ReadMFTAttribData(struct NTFSMFTAttr *, struct MFTAttr *, UBYTE *, UQUAD, ULONG, int);
IPTR ReadMFTAttrib(struct NTFSMFTAttr *, UBYTE *, UQUAD, ULONG, int);
LONG RecheckOverwriteMFT(struct NTFSMFTEntry *);
LONG OverwriteNativeExtents(struct NTFSMFTEntry *, UQUAD, UBYTE *, ULONG, ULONG *);
LONG OverwriteMFTData(struct NTFSMFTEntry *, UQUAD, UBYTE *, ULONG, ULONG *);
BOOL JournalHomePages(struct FSData *, UQUAD mft_home);
ULONG NTFSProtection(struct NTFSMFTEntry *, ULONG);
LONG SetJournalProtection(struct ExtFileLock *, ULONG);
void ReadDOSMetadata(struct NTFSMFTEntry *, struct FileInfoBlock *);
LONG SetJournalMetadata(struct ExtFileLock *, const UBYTE *, ULONG, ULONG);
LONG DeleteJournalEntry(struct ExtFileLock *);
LONG DeleteNativeEntry(struct ExtFileLock *);
LONG CreateNativeEntry(struct ExtFileLock *, UBYTE *, ULONG, BOOL, struct ExtFileLock **);
struct NTFSNativeIndexPositions;
LONG CreateNativeFileRecord(struct FSData *, UQUAD, const UBYTE *, ULONG, const char *, BOOL,
                            struct ExtFileLock **, unsigned *, BOOL *, unsigned *, struct NTFSNativeIndexPositions **);
LONG DeleteNativeFileRecord(struct NTFSMFTEntry *, unsigned, unsigned *, unsigned *, struct NTFSNativeIndexPositions **);
LONG RenameNativeFileRecord(struct NTFSMFTEntry *, unsigned, UQUAD, const UBYTE *, ULONG, unsigned *, BOOL *,
                            unsigned *, unsigned *, struct NTFSNativeIndexPositions **, struct NTFSNativeIndexPositions **,
                            struct NTFSNativeIndexPositions **);
LONG RenameNativeEntry(struct ExtFileLock *, struct ExtFileLock *, const UBYTE *, ULONG);
LONG RenameJournalEntry(struct ExtFileLock *, struct ExtFileLock *, const UBYTE *, ULONG);
LONG LinkNativeEntry(struct ExtFileLock *, const UBYTE *, ULONG, struct ExtFileLock *);
LONG LinkNativeFileRecord(struct NTFSMFTEntry *, UQUAD, const UBYTE *, ULONG, UBYTE *, unsigned *,
                          struct NTFSNativeIndexPositions **);
LONG LinkJournalEntry(struct ExtFileLock *, const UBYTE *, ULONG, struct ExtFileLock *);
LONG CreateJournalEntry(struct ExtFileLock *, UBYTE *, ULONG, BOOL, struct ExtFileLock **);
LONG UpdateJournalFile(struct ExtFileLock *, const UBYTE *, ULONG, UQUAD size, BOOL replace);
void RefreshFileLocks(struct NTFSMFTEntry *);
LONG SetMFTDate(struct ExtFileLock *, const struct DateStamp *, BOOL *changed);
struct MFTAttr *MapMFTAttrib (struct NTFSMFTAttr *, struct NTFSMFTEntry *, UBYTE);
struct MFTAttr *FindMFTAttrib(struct NTFSMFTAttr *, UBYTE);
void FreeMFTAttrib(struct NTFSMFTAttr *);
LONG CompareNTFSName(struct FSData *, const UBYTE *, ULONG, const UBYTE *, ULONG, LONG *);
LONG ProcessFSEntry(struct NTFSMFTEntry *, struct DirEntry *, ULONG **,
    UBYTE *, ULONG, struct NTFSNameLookup *);

/* ops.c */
LONG OpLockFile(struct ExtFileLock *, UBYTE *, ULONG, LONG, struct ExtFileLock **);
void OpUnlockFile(struct ExtFileLock *);
LONG OpCopyLock(struct ExtFileLock *, struct ExtFileLock **);
LONG OpLockParent(struct ExtFileLock *, struct ExtFileLock **);
LONG OpOpenFile(struct ExtFileLock *, UBYTE *, ULONG, LONG, struct ExtFileLock **);
LONG OpDeleteFile(struct ExtFileLock *, UBYTE *, ULONG);
LONG OpRenameFile(struct ExtFileLock *, UBYTE *, ULONG, struct ExtFileLock *, UBYTE *, ULONG);
LONG OpMakeHardLink(struct ExtFileLock *, UBYTE *, ULONG, struct ExtFileLock *);
LONG OpCreateDir(struct ExtFileLock *, UBYTE *, ULONG, struct ExtFileLock **);
LONG OpRead(struct ExtFileLock *, UBYTE *, UQUAD, UQUAD *);
LONG OpWrite(struct ExtFileLock *, UBYTE *, ULONG, ULONG *);
LONG OpSeek(struct ExtFileLock *, QUAD, LONG, UQUAD *);
LONG OpSetFileSize(struct ExtFileLock *, QUAD, LONG, UQUAD *);
LONG OpSetProtect(struct ExtFileLock *, UBYTE *, ULONG, ULONG);
LONG OpSetMetadata(struct ExtFileLock *, UBYTE *, ULONG, const UBYTE *, ULONG, ULONG);
LONG OpSetDate(struct ExtFileLock *, UBYTE *, ULONG, struct DateStamp *);
LONG OpAddNotify(struct NotifyRequest *);
LONG OpRemoveNotify(struct NotifyRequest *);

/* lock.c */
LONG TestLock(struct ExtFileLock *);
LONG LockFileByName(struct ExtFileLock *, UBYTE *, LONG, LONG, BOOL, struct ExtFileLock **);
LONG ReadLinkByName(struct ExtFileLock *, CONST_STRPTR, STRPTR, ULONG, LONG *);
LONG LockFile(struct DirEntry *, LONG, struct ExtFileLock **) ;
LONG LockRoot(LONG, struct ExtFileLock **);
LONG ChangeLockMode(struct ExtFileLock *, LONG);
LONG CopyLock(struct ExtFileLock *, struct ExtFileLock **);
void FreeLockEntry(struct ExtFileLock *fl);
void FreeLock(struct ExtFileLock *);

/* notify.c */
void SendNotify(struct NotifyRequest *);
void SendNotifyByLock(struct FSData *, struct GlobalLock *);
void SendNotifyForDate(struct ExtFileLock *);
void NotifyNameChanged(struct FSData *, UQUAD, UQUAD);
void NotifyEntryRemoved(struct ExtFileLock *);
void NotifyEntryMoved(struct ExtFileLock *, UQUAD, BOOL);
void SendNotifyByDirEntry(struct FSData *, struct DirEntry *);
void ProcessNotify(void); 

/* timer.c */
LONG InitTimer(void);
void CleanupTimer(void);
void RestartTimer(void);
void HandleTimer(void);

/* support.c */
int ilog2(ULONG);
void NTFS2DateStamp(const void *, struct DateStamp *);
BOOL DateStampToNTFS(const struct DateStamp *, UQUAD *);
#endif
