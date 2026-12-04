void InitCharsetTables(void);
BOOL ReadUnicodeTable(STRPTR name);


#define NTFS_MAX_NAME_UNITS 255u
#define NTFS_MAX_UTF8_NAME (3 * NTFS_MAX_NAME_UNITS)

ULONG NTFSNameToDisk(const struct FSData *, const UBYTE *, ULONG, UBYTE *, BOOL creating);
char *NTFSNameFromDisk(const struct FSData *, const UBYTE *, ULONG);
ULONG NTFSNamePrefix(const struct FSData *, const char *, ULONG length, ULONG limit);
