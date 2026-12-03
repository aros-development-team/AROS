/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#ifndef NTFS_JOURNAL_H
#define NTFS_JOURNAL_H

#include "ntfs_journal_disk.h"
#define NTFS_JOURNAL_BYTES (NTFS_JOURNAL_SECTORS << SECTORSIZE_SHIFT)

struct JournalImages {
    UBYTE *before;
    UBYTE *after;
};

struct JournalReplay {
    APTR pin[JOURNAL_PAGES];
    UBYTE *image[JOURNAL_PAGES];
    ULONG mask;
};

LONG StartJournal(struct FSData *, UQUAD partition_sectors, UQUAD serial,
                  struct JournalReplay *);
LONG ReplayJournal(struct FSData *, const struct JournalReplay *);
void ReleaseJournalReplay(struct FSData *, struct JournalReplay *);
LONG CommitJournal(struct FSData *, const struct JournalImages *, ULONG mask);

#endif
