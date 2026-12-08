/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#define _FILE_OFFSET_BITS 64
#define _XOPEN_SOURCE 700

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <mbedtls/aes.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>

#include "ntfs_log_image.h"
#include "ntfs_record.h"

#define EFS_HEADER_BYTES 84u
#define EFS_KEY_ENTRY_BYTES 20u
#define EFS_SECTOR_BYTES 512u
#define EFS_KEY_BYTES 32u
#define EFS_AES256 0x6610u
#define PRIVATE_KEY_MAX_BYTES (16u * 1024u)

static int ReadImage(void *context, uint64_t offset, void *data, uint32_t bytes)
{
    FILE *file = context;

#ifdef __AROS__
    if (fseeko64(file, offset, SEEK_SET) != 0)
#else
    if (fseeko(file, offset, SEEK_SET) != 0)
#endif
        return 0;
    return fread(data, 1, bytes, file) == bytes;
}

static int LoadPrivateKey(mbedtls_pk_context *key, mbedtls_ctr_drbg_context *random, const char *path)
{
    FILE *file = fopen(path, "rb");
    uint8_t *buffer;
    size_t bytes;
    int ok;

    if (!file)
        return 0;
    buffer = malloc(PRIVATE_KEY_MAX_BYTES + 1);
    if (!buffer) {
        fclose(file);
        return 0;
    }
    bytes = fread(buffer, 1, PRIVATE_KEY_MAX_BYTES + 1, file);
    ok = bytes && bytes <= PRIVATE_KEY_MAX_BYTES && !ferror(file);
    fclose(file);
    if (ok) {
        buffer[bytes] = 0;
        ok = mbedtls_pk_parse_key(key, buffer, bytes + 1, NULL, 0,
                                 mbedtls_ctr_drbg_random, random) == 0 &&
            mbedtls_pk_get_type(key) == MBEDTLS_PK_RSA;
    }
    mbedtls_platform_zeroize(buffer, PRIVATE_KEY_MAX_BYTES + 1);
    free(buffer);
    return ok;
}

static int UnwrapFileKey(mbedtls_pk_context *key, mbedtls_ctr_drbg_context *random,
                         const uint8_t *input, unsigned bytes, uint8_t *fek)
{
    uint8_t ciphertext[MBEDTLS_MPI_MAX_SIZE];
    uint8_t plain[16 + EFS_KEY_BYTES];
    size_t out = 0;
    unsigned i;
    int ok;

    if (bytes != mbedtls_pk_get_len(key) || bytes > sizeof(ciphertext))
        return 0;
    /* The EFS CryptoAPI blob stores the RSA integer least significant
     * byte first. The provider expects the PKCS #1 octet string. */
    for (i = 0; i < bytes; ++i)
        ciphertext[i] = input[bytes - 1 - i];
    ok = mbedtls_pk_decrypt(key, ciphertext, bytes, plain, &out, sizeof(plain),
                            mbedtls_ctr_drbg_random, random) == 0 &&
        out == sizeof(plain) && NTFSGet32(plain) == EFS_KEY_BYTES && NTFSGet32(plain + 8) == EFS_AES256;
    if (ok)
        memcpy(fek, plain + 16, EFS_KEY_BYTES);
    mbedtls_platform_zeroize(plain, sizeof(plain));
    return ok;
}

static int FileKeyFromList(const uint8_t *list, unsigned available, mbedtls_pk_context *key,
                           mbedtls_ctr_drbg_context *random, uint8_t *fek)
{
    unsigned count, at = 4, i;
    int found = 0;

    if (available < at)
        return 0;
    count = NTFSGet32(list);
    if (!count || count > (available - at) / EFS_KEY_ENTRY_BYTES)
        return 0;
    for (i = 0; i < count; ++i) {
        const uint8_t *entry = list + at;
        unsigned length, offset, bytes;

        if (available - at < EFS_KEY_ENTRY_BYTES)
            return 0;
        length = NTFSGet32(entry);
        bytes = NTFSGet32(entry + 8);
        offset = NTFSGet32(entry + 12);
        if (length > available - at || offset < EFS_KEY_ENTRY_BYTES || offset > length ||
            !bytes || bytes > length - offset)
            return 0;
        if (!found && NTFSGet32(entry + 16) == 0 && UnwrapFileKey(key, random, entry + offset, bytes, fek))
            found = 1;
        at += length;
    }
    return found;
}

/* MS-EFSR 2.2.2.1: legacy metadata with RSA key-list entries. */
static int ReadFileKey(const struct NTFSEFSInput *input, mbedtls_pk_context *key,
                        mbedtls_ctr_drbg_context *random, uint8_t *fek)
{
    const uint8_t *meta = input->metadata;
    unsigned size, version, users, agents, users_end, agents_end;

    if (input->metadata_bytes < EFS_HEADER_BYTES)
        return 0;
    size = NTFSGet32(meta);
    version = NTFSGet32(meta + 8);
    users = NTFSGet32(meta + 64);
    agents = NTFSGet32(meta + 68);
    if (size < EFS_HEADER_BYTES || size > input->metadata_bytes ||
        (version != 2 && version != 3) || users < EFS_HEADER_BYTES || users >= size ||
        (agents && (agents < EFS_HEADER_BYTES || agents >= size || agents == users)))
        return 0;

    users_end = agents > users ? agents : size;
    agents_end = users > agents ? users : size;
    return FileKeyFromList(meta + users, users_end - users, key, random, fek) ||
        (agents && FileKeyFromList(meta + agents, agents_end - agents, key, random, fek));
}

static int DecryptData(const struct NTFSEFSInput *input, const uint8_t *fek)
{
    const struct NTFSLogSource *source = &input->encrypted;
    mbedtls_aes_context aes;
    uint8_t sector[EFS_SECTOR_BYTES];
    uint64_t at;
    int ok = 0;

    mbedtls_aes_init(&aes);
    if (mbedtls_aes_setkey_dec(&aes, fek, 256) != 0)
        goto done;
    for (at = 0; at < input->size;) {
        uint64_t left = input->size - at;
        unsigned bytes = left < sizeof(sector) ? (unsigned)left : sizeof(sector);

        if (at < input->valid) {
            uint8_t iv[16];
            uint64_t valid = input->valid - at;

            /* Legacy AES EFS uses the logical byte offset in both
             * little-endian halves of the sector IV. */
            NTFSPut64(iv, UINT64_C(0x5816657be9161312) + at);
            NTFSPut64(iv + 8, UINT64_C(0x1989adbe44918961) + at);
            if (!source->read(source->context, at, sector, sizeof(sector)) ||
                mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, sizeof(sector), iv, sector, sector) != 0)
                goto done;
            if (valid < bytes)
                memset(sector + valid, 0, bytes - valid);
        } else {
            memset(sector, 0, bytes);
        }
        if (fwrite(sector, 1, bytes, stdout) != bytes)
            goto done;
        at += bytes;
    }
    ok = fflush(stdout) == 0;
done:
    mbedtls_platform_zeroize(sector, sizeof(sector));
    mbedtls_aes_free(&aes);
    return ok;
}

static int ImageLogIsClean(const struct NTFSLogImage *image)
{
    const struct NTFSLogSource *source = NTFSLogImageSource(image);
    uint8_t header[NTFS_LOG_SECTOR_BYTES];
    unsigned bytes;
    void *scratch;
    int ok;

    if (!NTFSReadLogHeader(source, header))
        return 0;
    bytes = NTFSLogScratchBytes(header);
    if (!bytes || !(scratch = malloc(bytes)))
        return 0;
    ok = NTFSInspectRecoveryLog(source, header, scratch, bytes) == NTFS_LOG_CLEAN;
    free(scratch);
    return ok;
}

static int DecryptImage(FILE *file, uint64_t record, const char *key_path)
{
    static const uint8_t personal[] = "AROS NTFSDecrypt";
    struct stat info;
    struct NTFSLogImage *image = NULL;
    struct NTFSEFSStream *stream = NULL;
    const struct NTFSEFSInput *input;
    mbedtls_pk_context key;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context random;
    uint8_t fek[EFS_KEY_BYTES] = {0};
    int ok = 0;

    if (fstat(fileno(file), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0) {
        fputs("An NTFS image file is required\n", stderr);
        return 0;
    }
    mbedtls_pk_init(&key);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&random);

    const struct NTFSImageIO io = { .volume = { file, info.st_size, ReadImage } };
    image = NTFSOpenLogImage(&io);
    if (!image) {
        fputs("Could not open the NTFS image\n", stderr);
        goto done;
    }
    if (!ImageLogIsClean(image)) {
        fputs("Could not verify a clean NTFS log. Recover the image before decrypting.\n", stderr);
        goto done;
    }
    stream = NTFSOpenEFSStream(image, record);
    if (!stream) {
        fputs("Could not read the EFS stream from the NTFS image\n", stderr);
        goto done;
    }
    input = NTFSGetEFSInput(stream);
    if (mbedtls_ctr_drbg_seed(&random, mbedtls_entropy_func, &entropy, personal, sizeof(personal) - 1) != 0) {
        fputs("Could not initialize the cryptographic random source\n", stderr);
        goto done;
    }
    if (!LoadPrivateKey(&key, &random, key_path)) {
        fputs("Could not load an unencrypted RSA private key from the PEM file\n", stderr);
        goto done;
    }
    if (!ReadFileKey(input, &key, &random, fek)) {
        fputs("The EFS metadata or cipher is unsupported, or this key cannot unlock the file\n", stderr);
        goto done;
    }
    ok = DecryptData(input, fek);
    if (!ok)
        fputs("Could not finish writing the decrypted data\n", stderr);
done:
    mbedtls_platform_zeroize(fek, sizeof(fek));
    mbedtls_pk_free(&key);
    mbedtls_ctr_drbg_free(&random);
    mbedtls_entropy_free(&entropy);
    NTFSCloseEFSStream(stream);
    NTFSCloseLogImage(image);
    return ok;
}

int main(int argc, char **argv)
{
    char *end;
    uint64_t record;
    FILE *file;
    int ok;

    if (argc != 4) {
        fputs("Usage: NTFSDecrypt IMAGE MFT_RECORD RSA_PRIVATE_KEY.pem > OUTPUT\n"
              "Use an unencrypted RSA private key in PEM format. Discard any output if decryption fails.\n", stderr);
        return 20;
    }
    errno = 0;
    record = strtoull(argv[2], &end, 10);
    if (errno || argv[2][0] < '0' || argv[2][0] > '9' || *end) {
        fputs("MFT_RECORD must be a decimal record number\n", stderr);
        return 20;
    }
    file = fopen(argv[1], "rb");
    if (!file) {
        perror(argv[1]);
        return 20;
    }
    ok = DecryptImage(file, record, argv[3]);
    fclose(file);
    return ok ? 0 : 20;
}
