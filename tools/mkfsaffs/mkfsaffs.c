/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Formats a whole device or image file as one FFS volume (no RDB).
*/

#include <stdio.h>
#include <stdlib.h>

#include <adf/adflib.h>

int main(int argc, char *argv[])
{
    struct AdfDevice *hd;
    struct AdfVolume *vol;
    char *info;

    printf("mkfsaffs v0.03\n");

    if (argc != 3)
    {
        printf("Usage: mkfsaffs <devname> <volname>\n");
        exit(1);
    }

    if (adfLibInit() != ADF_RC_OK)
        exit(1);

    /* Plain file I/O, which finds the size of a block device or a file
       (the Linux native driver refuses most devices, see parthenogenesis) */
    hd = adfDevOpenWithDriver("dump", argv[1], ADF_ACCESS_MODE_READWRITE);
    if (!hd) {
        fprintf(stderr, "can't open device\n");
        adfLibCleanUp(); exit(1);
    }

    /* One cylinder per block: the volume covers the whole device */
    hd->geometry.cylinders = hd->sizeBlocks;
    hd->geometry.heads = 1;
    hd->geometry.sectors = 1;

    if (adfCreateHdFile(hd, argv[2], ADF_DOSFS_FFS) != ADF_RC_OK) {
        fprintf(stderr, "can't create the volume\n");
        adfDevClose(hd);
        adfLibCleanUp(); exit(1);
    }

    vol = adfVolMount(hd, 0, ADF_ACCESS_MODE_READONLY);
    if (!vol) {
        adfDevClose(hd);
        fprintf(stderr, "can't mount volume\n");
        adfLibCleanUp(); exit(1);
    }
    info = adfVolGetInfo(vol);
    if (info) {
        printf("%s", info);
        free(info);
    }

    /* unmounts */
    adfVolUnMount(vol);
    adfDevClose(hd);

    adfLibCleanUp();

    return 0;
}
