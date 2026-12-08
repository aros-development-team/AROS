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

/* A 1 KiB base file record can contain fewer than 342 allocated runs
 * (at least 3 bytes each). This also leaves room to split a run at EOF. */
#define JOURNAL_RELEASE_LIMIT 456u

struct JournalRelease {
    ULONG first, count;
};

struct JournalReplay {
    APTR pin[NTFS_JOURNAL_SLOTS];
    UBYTE *image[NTFS_JOURNAL_SLOTS];
    UQUAD sector[NTFS_JOURNAL_SLOTS];
    ULONG mask;
    BOOL grows_mft;
    struct JournalRelease *releases;
    ULONG release_count;
};

BOOL JournalPageFits(const struct FSData *, ULONG kind, UQUAD sector);
LONG StartJournal(struct FSData *, UQUAD partition_sectors, UQUAD serial,
                  struct JournalReplay *);
LONG ReplayJournal(struct FSData *, const struct JournalReplay *);
void ReleaseJournalReplay(struct FSData *, struct JournalReplay *);
LONG CommitJournal(struct FSData *, const struct JournalImages *, ULONG mask);
LONG CommitJournalWithReleases(struct FSData *, const struct JournalImages *, ULONG mask,
                               const struct JournalRelease *, ULONG release_count);

#endif
