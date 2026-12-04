/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#ifndef NTFS_JOURNAL_H
#define NTFS_JOURNAL_H

#include "ntfs_journal_disk.h"
#define NTFS_JOURNAL_BYTES (NTFS_JOURNAL_SECTORS << SECTORSIZE_SHIFT)

/* Address classes used only by the v5 descriptor. Fixed slots retain their
 * v4 numbering regardless of the class stored in a v5 slot.
 */
enum {
    JOURNAL_INDEX_BLOCK = JOURNAL_PAGES,
    JOURNAL_ROOT_RECORD,
    JOURNAL_MFT_HEADER,
    JOURNAL_MFT_MIRROR
};

struct JournalImages {
    UBYTE *before;
    UBYTE *after;
    UQUAD sector;
    ULONG kind;
    ULONG directory;
};

struct JournalReplay {
    APTR pin[NTFS_JOURNAL_SLOTS];
    UBYTE *image[NTFS_JOURNAL_SLOTS];
    UQUAD sector[NTFS_JOURNAL_SLOTS];
    ULONG mask;
    BOOL grows_mft;
};

BOOL JournalPageFits(const struct FSData *, ULONG kind, UQUAD sector);
LONG StartJournal(struct FSData *, UQUAD partition_sectors, UQUAD serial,
                  struct JournalReplay *);
LONG ReplayJournal(struct FSData *, const struct JournalReplay *);
void ReleaseJournalReplay(struct FSData *, struct JournalReplay *);
LONG CommitJournal(struct FSData *, const struct JournalImages *, ULONG mask);

#endif
