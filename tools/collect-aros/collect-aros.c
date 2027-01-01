/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include "env.h"
#include "misc.h"
#include "docommand.h"
#include "backend.h"
#include "ldscript.h"
#include "gensets.h"

#define EXTRA_ARG_CNT 2

#define EI_OSABI        7
#define EI_ABIVERSION   8

#define ELFOSABI_AROS   15


static char *ldscriptname, *tempoutput, *ldresponse, *ld_name, *strip_name;
static FILE *ldscriptfile;

int have_gnunm = 0;

static void exitfunc(void)
{
    if (ldscriptfile != NULL)
        fclose(ldscriptfile);

    if (getenv("COLLECT_AROS_DEBUG") != NULL)
    {
        fprintf(stderr, "[collect-aros] keeping intermediates: tempoutput=%s ldscript=%s ldresponse=%s\n",
            tempoutput ? tempoutput : "(none)", ldscriptname ? ldscriptname : "(none)",
            ldresponse ? ldresponse : "(none)");
        return;
    }

    if (ldscriptname != NULL)
        remove(ldscriptname);

    if (tempoutput != NULL)
        remove(tempoutput);

    if (ldresponse != NULL)
        remove(ldresponse);
}

static int set_os_and_abi(const char *file)
{
    int f;
    const unsigned char osabi = ELFOSABI_AROS;
    const unsigned char abiversion = 1;

    /* Modify OS and ABI fields */

    f = open(file, O_RDWR);
    if (f >= 0) {
        lseek(f, EI_OSABI, SEEK_SET);
        if (write(f, &osabi, 1) == 1) {
            lseek(f, EI_ABIVERSION, SEEK_SET);
            if (write(f, &abiversion, 1) == 1) {
                close(f);
                return 1;
            }
        }
    }

    perror(file);
    if (f >= 0)
            close(f);
    return 0;
}

struct libentry
{
    int idx;
    char *str;
};

#define ISWS(c) ((c)==' '||(c)=='\t'||(c)=='\n'||(c)=='\r'||(c)=='\f'||(c)=='\v')

/* Expand @file response-file arguments into the argument list. clang switches to
   a response file when the linker command line is long (e.g. stdc.library's
   ~1700 objects); it then invokes us as `collect-aros @/tmp/response-XXX`. Without
   expanding it here we never parse -o and write to the default "a.out", so the
   real module is never produced. Tokens are whitespace-separated with '...'/"..."
   grouping and \-escapes (the GNU/clang response-file syntax); we parse in place
   (parsed length never exceeds the raw length) and keep the file buffer alive
   since the resulting argv entries point into it (this tool is short-lived). */
static char **expand_response_files(int *pargc, char **argv)
{
    int argc = *pargc, i, n = 0;
    long extra = 0;
    struct stat st;
    char **out;

    for (i = 0; i < argc; i++)
        if (argv[i] && argv[i][0] == '@' && stat(&argv[i][1], &st) == 0)
            extra += st.st_size + 1;          /* upper bound on token count */

    if (extra == 0)
        return argv;                          /* nothing to expand */

    out = xmalloc(sizeof(char *) * (argc + extra + 1));
    for (i = 0; i < argc; i++)
    {
        FILE *f;
        if (argv[i] && argv[i][0] == '@' && (f = fopen(&argv[i][1], "rb")) != NULL)
        {
            long len;
            char *buf, *p;

            fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
            buf = xmalloc(len + 1);
            len = fread(buf, 1, len, f);
            buf[len] = '\0';
            fclose(f);

            for (p = buf; *p; )
            {
                char *tok, *w;
                while (ISWS(*p)) p++;
                if (!*p) break;
                tok = w = p;
                while (*p && !ISWS(*p))
                {
                    if (*p == '"' || *p == '\'')
                    {
                        char q = *p++;
                        while (*p && *p != q) { if (*p == '\\' && p[1]) p++; *w++ = *p++; }
                        if (*p == q) p++;
                    }
                    else if (*p == '\\' && p[1]) { p++; *w++ = *p++; }
                    else *w++ = *p++;
                }
                if (*p) p++;                   /* step past the separator */
                *w = '\0';                     /* terminate token (w <= old p) */
                out[n++] = tok;
            }
        }
        else
            out[n++] = argv[i];
    }
    out[n] = NULL;
    *pargc = n;
    return out;
}

static void write_response_argument(FILE *file, const char *arg)
{
    const unsigned char *p = (const unsigned char *)arg;

    if (fputc('"', file) == EOF)
        fatal(ldresponse, strerror(errno));

    while (*p)
    {
        if ((*p == '\\' || *p == '"') && fputc('\\', file) == EOF)
            fatal(ldresponse, strerror(errno));
        if (fputc(*p++, file) == EOF)
            fatal(ldresponse, strerror(errno));
    }

    if (fputs("\"\n", file) == EOF)
        fatal(ldresponse, strerror(errno));
}

/*
 * The symbols every generated linker script defines (the PROVIDE() lines
 * of ldscript.h). A reference to one of them is still undefined in the
 * relocatable object, and no library has to be searched for it.
 */
int ldscript_defines(const char *name)
{
    static const char * const provided[] =
    {
        "_GLOBAL_OFFSET_TABLE_",
        "__exidx_start", "__exidx_end",
        "__eh_frame_start", "__eh_frame_end",
        "__bss_start", "_edata", "edata", "_end",
        NULL
    };
    int i;

    for (i = 0; provided[i] != NULL; i++)
    {
        if (strcmp(name, provided[i]) == 0)
            return 1;
    }

    return 0;
}

/* The argument of --sysroot=, NULL when the linker got none */
static const char *link_sysroot;

char *objlib_path(const char *name)
{
    static const char libsubdir[] = "/lib/";
    char *path;

    /*
     * The compiler driver passes the sysroot of the link: its configured one,
     * or the one the user gave to link against another SDK. Everything else
     * in the link comes from there, so these files have to as well.
     */
    if (link_sysroot != NULL && link_sysroot[0] != '\0')
    {
        path = xmalloc(strlen(link_sysroot) + sizeof(libsubdir) + strlen(name));
        sprintf(path, "%s%s%s", link_sysroot, libsubdir, name);
        if (access(path, F_OK) == 0)
            return path;
        free(path);
    }

    path = xmalloc(strlen(OBJLIBDIR) + strlen(name) + 2);
    sprintf(path, "%s/%s", OBJLIBDIR, name);
    return path;
}

static void docommand_ld(char *command, char *argv[])
{
    FILE *response;
    char *responsearg;
    char *responseargv[3];
    size_t len;
    int i;

    if (ldresponse == NULL)
    {
        ldresponse = make_temp_file(NULL);
        if (ldresponse == NULL)
            fatal("make_temp_file()", strerror(errno));
    }

    response = fopen(ldresponse, "w");
    if (response == NULL)
        fatal(ldresponse, strerror(errno));

    for (i = 1; argv[i] != NULL; i++)
        write_response_argument(response, argv[i]);

    if (fclose(response) != 0)
        fatal(ldresponse, strerror(errno));

    len = strlen(ldresponse); /* Flawfinder: ignore */
    responsearg = xmalloc(len + 2);
    responsearg[0] = '@';
    strcpy(&responsearg[1], ldresponse);

    responseargv[0] = command;
    responseargv[1] = responsearg;
    responseargv[2] = NULL;

    if (getenv("COLLECT_AROS_DEBUG") != NULL)
        fprintf(stderr, "[collect-aros] linker response file: %s\n", ldresponse);

    docommandvp(command, responseargv);
    free(responsearg);
}

/*
 * Not every linker that can be used here knows --force-group-allocation
 * (GNU ld does from 2.29 on, LLD from 17 on), and one that does not rejects
 * the whole command line, so the linker is asked. The native linker is the
 * GNU ld this program is installed with.
 */
static int ld_has_force_group_allocation(const char *ld)
{
#ifdef _NATIVE_
    return 1;
#else
    static int known = -1;

    if (known < 0)
    {
        char *cmd = xmalloc(strlen(ld) + 64);

        set_compiler_path();
#ifdef _WIN32
        sprintf(cmd, "\"%s\" --force-group-allocation --version >NUL 2>&1", ld);
#else
        sprintf(cmd, "\"%s\" --force-group-allocation --version >/dev/null 2>&1", ld);
#endif
        known = (system(cmd) == 0);
        free(cmd);
    }

    return known;
#endif
}

int main(int argc, char *argv[])
{
    argv = expand_response_files(&argc, argv);
    struct libentry llibs[argc];
    struct libentry rellibs[argc];
    char *output, **ldargs;
    char *do_verbose = NULL;
    /* incremental = 1 -> don't do final linking.
       incremental = 2 -> don't do final linking AND STILL produce symbol sets.  */
    int incremental = 0, ignore_undefined_symbols = 0;
    int strip_all   = 0;
    int cnt, i, libcnt = 0, relcnt = 0;
    char *linkAddress = NULL;

    setnode *setlist = NULL, *liblist = NULL, *extralist = NULL;

    program_name = argv[0];
    ld_name = LD_NAME;
    strip_name = STRIP_NAME;
    atexit(exitfunc);

    /* Do some stuff with the arguments */
    output = "a.out";
    for (cnt = 1; argv[cnt]; cnt++)
    {
        /* We've encountered an option */
        if (argv[cnt][0]=='-')
        {
            /* Get the output file name */
            if (argv[cnt][1]=='o')
                output = argv[cnt][2]?&argv[cnt][2]:argv[++cnt];
            else
            /* The sysroot of this link; the option itself goes on to ld */
            if (strncmp(&argv[cnt][1], "-sysroot=", 9) == 0)
                link_sysroot = &argv[cnt][10];
            else
            /* Incremental linking is requested */
            if ((argv[cnt][1]=='r' || argv[cnt][1]=='i') && argv[cnt][2]=='\0')
                incremental  = 1;
            else
            /* Incremental, but produce the symbol sets */
            if (strncmp(&argv[cnt][1], "Ur", 3) == 0)
            {
                incremental  = 2;
                
                argv[cnt][1] = 'r';  /* Just some non-harming option... */
                argv[cnt][2] = '\0';
            }
            else
            /* linklib */
            if (strncmp(&argv[cnt][1], "l", 1) == 0)
            {
                int lnlen = strlen(&argv[cnt][2]);
                if ((lnlen > 4) && (strcmp("_rel", &argv[cnt][lnlen - 2]) == 0))
                {
                    rellibs[relcnt].idx = cnt;
                    rellibs[relcnt++].str = &argv[cnt][2];
                }
                else
                {
                    llibs[libcnt].idx = cnt;
                    llibs[libcnt++].str = &argv[cnt][2];
                }
            }
            else
            /* Complete stripping is requested, but we do it our own way */
            /* Ignoring of missing symbols is requested */
            if (strncmp(&argv[cnt][1], "ius", 4) == 0)
            {
                ignore_undefined_symbols = 1;
                argv[cnt][1] = 'r';  /* Just some non-harming option... */
                argv[cnt][2] = '\0';
            }
            else
            /* Complete stripping is requested, but we do it our own way */
            if (argv[cnt][1]=='s' && argv[cnt][2]=='\0')
            {
                strip_all = 1;
                argv[cnt][1] = 'r'; /* Just some non-harming option... */
            }
            else
            /* Start address specified .. */
            if ((strncmp(&argv[cnt][1], "Ttext", 6) == 0) || ((strncmp(&argv[cnt][1], "Wl,-Ttext", 10) == 0)))
            {
                if (argv[cnt][1] =='T')
                    linkAddress = &argv[cnt][7];
                else
                    linkAddress = &argv[cnt][11];
            }
            else
            /* Use the specified linker.. */
            if ((strncmp(&argv[cnt][1], "-ld-path", 8) == 0) || ((strncmp(&argv[cnt][1], "Wl,--ld-path", 12) == 0)))
            {
                if (argv[cnt][1] =='-')
                    ld_name = &argv[cnt][10];
                else
                    ld_name = &argv[cnt][14];
                argv[cnt][1] = 'r';  /* Just some non-harming option... */
                argv[cnt][2] = '\0';
                break;
            }
            else
            /* The user just requested help info, don't do anything else */
            if (strncmp(&argv[cnt][1], "-help", 6) == 0)
            {
                /* I know, it's not incremental linking we're after, but the end result
                   is the same */
                incremental = 1;
                break;
            }
            else
            /* verbose output */
            if (strncmp(&argv[cnt][1], "-verbose", 9) == 0)
            {
                do_verbose = argv[cnt];
                break;
            }
        }
    }

    /* --version and --help make ld report and exit without linking anything,
       so there is nothing for us to collect: run ld once and be done. Going
       through the passes below would leave the first pass with an empty
       output file, which the pass after it then fails to read. Build systems
       probe the linker this way - mozjs does - so this has to work. */
    for (cnt = 1; argv[cnt] != NULL; cnt++)
    {
        if (strcmp(argv[cnt], "--version") == 0
         || strcmp(argv[cnt], "--help") == 0)
        {
            argv[0] = ld_name;
            docommandvp(ld_name, argv);
            return 0;
        }
    }

    ldargs = xmalloc(sizeof(char *) * (argc + EXTRA_ARG_CNT
        + ((incremental == 1) ? 0 : 2) + 1));

    ldargs[0] = ld_name;
    ldargs[1] = OBJECT_FORMAT;
    ldargs[2] = "-r";

    for (i = 1; i < argc; i++)
        ldargs[i + EXTRA_ARG_CNT] = argv[i];
    cnt = argc + EXTRA_ARG_CNT;

    if (incremental != 1)
    {
        if
        (
            !(tempoutput   = make_temp_file(NULL))     ||
            !(ldscriptname = make_temp_file(NULL))     ||
            !(ldscriptfile = fopen(ldscriptname, "w"))
        )
        {
            fatal(ldscriptname ? ldscriptname : "make_temp_file()", strerror(errno));
        }

        ldargs[cnt++] = "-o";
        ldargs[cnt++] = tempoutput;
    }

    // Fixup relbase lib linking 
    if (relcnt > 0)
    {
        int relid, libid;
        for (relid = 0; relid < relcnt; relid++)
            for (libid = 0; libid < libcnt; libid++)
            {
                if (!strncmp(llibs[libid].str, rellibs[relid].str, strlen(llibs[libid].str)))
                {
                    ldargs[llibs[libid].idx + EXTRA_ARG_CNT] = ldargs[rellibs[relid].idx + EXTRA_ARG_CNT];
                }
            }
    }
      
    ldargs[cnt] = NULL;

    if (getenv("COLLECT_AROS_DEBUG") != NULL)
    {
        int dbgi;
        fprintf(stderr, "[collect-aros] relocatable link command:\n[collect-aros]");
        for (dbgi = 0; ldargs[dbgi] != NULL; dbgi++)
            fprintf(stderr, " %s", ldargs[dbgi]);
        fprintf(stderr, "\n");
    }

    docommand_ld(ld_name, ldargs);

    if (incremental == 1)
        return set_os_and_abi(output) ? EXIT_SUCCESS : EXIT_FAILURE;

    /*
       * initalize the backend and process the 
       * remaining work
       */
    backend_init(ldargs[0]);

    /*
     * The GCC LTO linker plugin only resolves "pass-through" libraries (the
     * standard AROS link sequence) during the relocatable stage above. Symbols
     * that are provided by direct, non pass-through static archives passed on
     * the command line (e.g. -lpthread) can therefore be left undefined in the
     * intermediate object, even though the archive was present. Re-supply the
     * libraries (and all -L search paths) to the final link so ld can pull the
     * required members and resolve those symbols (including any further symbols
     * those members pull from the standard libraries). The compiler's own
     * support libraries go back too: a member pulled in here can reference
     * one of their helpers - libstdc++'s aligned operator new calls
     * __popcountsi2 on a target with no popcount instruction - and the
     * driver passes their search paths as -L, so ld finds them again.
     */
    char **libargv = xmalloc(sizeof(char *) * (argc + 2));
    int libargc = 0;
    /*
     * Only perform the re-supply when the relocatable object actually has
     * undefined symbols left over from the plugin stage. Clean links - which
     * is every core AROS module and by far the common case - then take exactly
     * the original final-link path and are completely unaffected by this fixup
     * (no extra libraries, no --allow-multiple-definition).
     */
    if (has_undefined_symbols(tempoutput))
    {
        if (getenv("COLLECT_AROS_DEBUG") != NULL)
            fprintf(stderr, "[collect-aros] relocatable object has undefined symbols;"
                            " re-supplying libraries to the final link\n");
        /*
         * Members of the re-supplied archives may already have been pulled into the
         * relocatable object during the plugin stage (e.g. when only some of a
         * library's symbols were left undefined). Allow the resulting identical
         * duplicate definitions rather than erroring on them.
         */
        libargv[libargc++] = "--allow-multiple-definition";
        for (i = 1; i < argc; i++)
        {
            if (argv[i][0] != '-')
            {
                /* re-supply explicit static archives (e.g. libtool convenience
                   libraries) - a member defining a symbol that is only referenced
                   by a later -l library may not have been pulled during the plugin
                   stage */
                size_t l = strlen(argv[i]);
                if (l > 2 && strcmp(&argv[i][l - 2], ".a") == 0)
                    libargv[libargc++] = argv[i];
                continue;
            }

            if (argv[i][1] == 'L')
            {
                /* keep all library search paths, including the separate "-L" "path"
                   form */
                libargv[libargc++] = argv[i];
                if (argv[i][2] == '\0' && (i + 1) < argc)
                    libargv[libargc++] = argv[++i];
            }
            else if (argv[i][1] == 'l')
            {
                /* keep every library, including the separate "-l" "name"
                   form */
                libargv[libargc++] = argv[i];
                if (argv[i][2] == '\0' && (i + 1) < argc)
                    libargv[libargc++] = argv[++i];
            }
        }
    }

    /*
     * The set and library lists that go into the linker script are read from
     * the relocatable object. What the final link adds to it is not in them:
     * the files collect_extra() finds (libpthread, the C++ pure virtual
     * handler) and members of the re-supplied libraries. An .aros.set.*
     * section of such a member then stays out of its list whenever no other
     * input has an entry for the same set and priority, and the init or exit
     * function in it is never called. So link those inputs into the
     * relocatable object first and read the lists from the result. A member
     * added here can need one of the extra files itself, so look again, a
     * few times at most.
     */
    {
#if defined(TARGET_FORMAT_EXE)
        /* the final link of these targets does not take the libraries */
        int mergelibs = 0;
#elif defined(OBJECT_FORMAT_EXTRA_FINAL)
        int mergelibs = (incremental != 0);
#else
        int mergelibs = 1;
#endif
        int pass;

        for (pass = 0; pass < 3; pass++)
        {
            struct setnode *n;
            char *merged, **mergeargv;
            int mergeargc = 0, extracnt = 0, li;

            extralist = NULL;
            collect_extra(tempoutput, &extralist);
            for (n = extralist; n; n = n->next)
                extracnt++;

            /*
             * Only when it can add something: an extra file, or, the first
             * time, a library member. A member is taken for a reference
             * that is not weak and that the linker script does not define;
             * what an ordinary program has left at this point (weak
             * __aros_libreq_* references, __eh_frame_start) takes none.
             */
            if (extracnt == 0 && (pass > 0 || !mergelibs || libargc == 0
                    || !has_library_references(tempoutput)))
                break;

            if (getenv("COLLECT_AROS_DEBUG") != NULL)
                fprintf(stderr, "[collect-aros] linking %d extra file(s)%s into"
                                " the relocatable object before the sets are read\n",
                                extracnt, (mergelibs && libargc) ? " and the libraries" : "");

            if (!(merged = make_temp_file(NULL)))
                fatal("make_temp_file()", strerror(errno));

            mergeargv = xmalloc(sizeof(char *) * (extracnt + libargc + 7));
            mergeargv[mergeargc++] = ld_name;
            mergeargv[mergeargc++] = OBJECT_FORMAT;
            mergeargv[mergeargc++] = "-r";
            mergeargv[mergeargc++] = "-o";
            mergeargv[mergeargc++] = merged;
            mergeargv[mergeargc++] = tempoutput;
            for (n = extralist; n; n = n->next)
                mergeargv[mergeargc++] = n->secname;
            if (mergelibs)
            {
                for (li = 0; li < libargc; li++)
                    mergeargv[mergeargc++] = libargv[li];
            }
            mergeargv[mergeargc] = NULL;

            docommand_ld(ld_name, mergeargv);
            free(mergeargv);

            if (getenv("COLLECT_AROS_DEBUG") == NULL)
                remove(tempoutput);
            tempoutput = merged;
        }

        /* they are part of the relocatable object now */
        extralist = NULL;
    }

    collect_sets(tempoutput, &setlist);
    collect_libs(tempoutput, &liblist);

    if (linkAddress != NULL)
        fprintf(ldscriptfile, "ENTRY(_start)\n");

    if (setlist) {
        struct setnode *n;
        for (n = setlist; n; n = n->next) {
            if (strncmp(n->secname,".aros.set.",10) == 0) {
               fprintf(ldscriptfile, "EXTERN(__%s__symbol_set_handler_missing)\n", &n->secname[10]);
            }
        }
    }

    fwrite(LDSCRIPT_PART1, sizeof(LDSCRIPT_PART1) - 1, 1, ldscriptfile);
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  . = %s;\n", linkAddress);
#ifdef TARGET_FORMAT_EXE
    fprintf(ldscriptfile, "  .tag  :\n");
#else
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  .tag   :\n");
    else
        fprintf(ldscriptfile, "  .tag 0 :\n");
#endif
    fwrite(LDSCRIPT_PART2A, sizeof(LDSCRIPT_PART2A) - 1, 1, ldscriptfile);
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "\n");
    else
        fprintf(ldscriptfile, "=0x90909090\n");
#ifdef TARGET_FORMAT_EXE
    fprintf(ldscriptfile, "  . = SEGMENT_START(\"text-segment\", 0x80000000);\n");
    fprintf(ldscriptfile, "  .text  :\n");
#else
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  .text   :\n");
    else
        fprintf(ldscriptfile, "  .text 0 :\n");
#endif
    fwrite(LDSCRIPT_PART2B, sizeof(LDSCRIPT_PART2B) - 1, 1, ldscriptfile);
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "    KEEP(*(.text._start))\n");
    fwrite(LDSCRIPT_PART3A, sizeof(LDSCRIPT_PART3A) - 1, 1, ldscriptfile);
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "\n\n");
    else
        fprintf(ldscriptfile, "=0x90909090\n\n");
#ifdef TARGET_FORMAT_EXE
    fprintf(ldscriptfile, "  . = SEGMENT_START(\"rodata-segment\", . );\n");
    fprintf(ldscriptfile, "  .rodata   :\n");
#else
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  .rodata    :\n");
    else
        fprintf(ldscriptfile, "  .rodata  0 :\n");
#endif
    fwrite(LDSCRIPT_PART3B, sizeof(LDSCRIPT_PART3B) - 1, 1, ldscriptfile);
    emit_sets(setlist, ldscriptfile);
    emit_libs(liblist, ldscriptfile);
    fprintf(ldscriptfile, "  }\n");
#ifdef TARGET_FORMAT_EXE
    fprintf(ldscriptfile, "  .rodata1  : { *(.rodata1) }\n");
#else
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  .rodata1   : { *(.rodata1) }\n");
    else
        fprintf(ldscriptfile, "  .rodata1 0 : { *(.rodata1) }\n");
#endif
    fwrite(LDSCRIPT_PART4A, sizeof(LDSCRIPT_PART4A) - 1, 1, ldscriptfile);
#ifdef TARGET_FORMAT_EXE
    fprintf(ldscriptfile, "  .sdata2   : { *(.sdata2) *(.sdata2.*) *(.gnu.linkonce.s2.*) }\n");
    fprintf(ldscriptfile, "  .sbss2    : { *(.sbss2)  *(.sbss2.*)  *(.gnu.linkonce.sb2.*) }\n\n");
    fprintf(ldscriptfile, "  .data   :\n");
#else
    if (linkAddress != NULL)
    {
        fprintf(ldscriptfile, "  .sdata2    : { *(.sdata2) *(.sdata2.*) *(.gnu.linkonce.s2.*) }\n");
        fprintf(ldscriptfile, "  .sbss2     : { *(.sbss2)  *(.sbss2.*)  *(.gnu.linkonce.sb2.*) }\n\n");
        fprintf(ldscriptfile, "  .data      :\n");
    }
    else
    {
        fprintf(ldscriptfile, "  .sdata2  0 : { *(.sdata2) *(.sdata2.*) *(.gnu.linkonce.s2.*) }\n");
        fprintf(ldscriptfile, "  .sbss2   0 : { *(.sbss2)  *(.sbss2.*)  *(.gnu.linkonce.sb2.*) }\n\n");
        fprintf(ldscriptfile, "  .data    0 :\n");
    }
#endif
    fwrite(LDSCRIPT_PART4B, sizeof(LDSCRIPT_PART4B) - 1, 1, ldscriptfile);
#ifdef TARGET_FORMAT_EXE
#else
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  .data1              : { *(.data1) }\n");
    else
        fprintf(ldscriptfile, "  .data1            0 : { *(.data1) }\n");
#endif
#if defined(TARGET_CPU_i386) || defined(TARGET_CPU_x86_64)
    fwrite(LDSCRIPT_PART4C, sizeof(LDSCRIPT_PART4C) - 1, 1, ldscriptfile);
#endif
    fwrite(LDSCRIPT_PART4D, sizeof(LDSCRIPT_PART4D) - 1, 1, ldscriptfile);
#ifdef TARGET_FORMAT_EXE
    fprintf(ldscriptfile, "  .eh_frame          :\n");
#else
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  .eh_frame           :\n");
    else
        fprintf(ldscriptfile, "  .eh_frame         0 :\n");
#endif
    fwrite(LDSCRIPT_PART4E, sizeof(LDSCRIPT_PART4E) - 1, 1, ldscriptfile);
    /* Append .eh_frame terminator only on final stage */
    if (incremental == 0)
        fputs("LONG(0)\n", ldscriptfile);
    fwrite(LDSCRIPT_PART5A, sizeof(LDSCRIPT_PART5A) - 1, 1, ldscriptfile);
#ifdef TARGET_FORMAT_EXE
    fprintf(ldscriptfile, "  .gcc_except_table  : { *(.gcc_except_table) }\n");
#else
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  .gcc_except_table   : { *(.gcc_except_table) }\n");
    else
        fprintf(ldscriptfile, "  .gcc_except_table 0 : { *(.gcc_except_table) }\n");
#endif
    fwrite(LDSCRIPT_PART5B, sizeof(LDSCRIPT_PART5B) - 1, 1, ldscriptfile);
#ifdef TARGET_FORMAT_EXE
    fprintf(ldscriptfile, "  .sdata    :\n");
#else
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  .sdata     :\n");
    else
        fprintf(ldscriptfile, "  .sdata   0 :\n");
#endif
    fwrite(LDSCRIPT_PART5C, sizeof(LDSCRIPT_PART5C) - 1, 1, ldscriptfile);
#ifdef TARGET_FORMAT_EXE
    fprintf(ldscriptfile, "  .sbss  :\n");
#else
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  .sbss   :\n");
    else
        fprintf(ldscriptfile, "  .sbss 0 :\n");
#endif
    fwrite(LDSCRIPT_PART5D, sizeof(LDSCRIPT_PART5D) - 1, 1, ldscriptfile);
#ifdef TARGET_FORMAT_EXE
    fprintf(ldscriptfile, "  .bss  :\n");
#else
    if (linkAddress != NULL)
        fprintf(ldscriptfile, "  .bss   :\n");
    else
        fprintf(ldscriptfile, "  .bss 0 :\n");
#endif
    fwrite(LDSCRIPT_PART5E, sizeof(LDSCRIPT_PART5E) - 1, 1, ldscriptfile);
    fwrite(LDSCRIPT_PART6, sizeof(LDSCRIPT_PART6) - 1, 1, ldscriptfile);

    fclose(ldscriptfile);
    ldscriptfile = NULL;

    char **cmdargv;
    int argallocs = libargc;
    if (extralist) {
        struct setnode *n;
        for (n = extralist; n; n = n->next)
            argallocs += 1;
    }

#ifdef TARGET_FORMAT_EXE
    if (incremental == 0)
    {
#ifdef OBJECT_FORMAT_EXTRA_FINAL
        argallocs += 10;
        cmdargv = xmalloc(sizeof(char *) * (argallocs + 1));
        cmdargv[0] = ld_name;
        cmdargv[1] = OBJECT_FORMAT;
        cmdargv[2] = OBJECT_FORMAT_EXTRA_FINAL;
        cmdargv[3] = "-o";
        cmdargv[4] = output;
        cmdargv[5] = tempoutput;

        cnt = 0;
        if (extralist) {
        struct setnode *n;
        for (n = extralist; n; n = n->next)
            cmdargv[6 + cnt++] = n->secname;
        }
    
        cmdargv[6 + cnt] = "-T";
        cmdargv[7 + cnt] = ldscriptname;
        cmdargv[8 + cnt] = do_verbose;
        cmdargv[9 + cnt] = NULL;

        docommand_ld(ld_name, cmdargv);
#else
        argallocs += 9;
        cmdargv = xmalloc(sizeof(char *) * (argallocs + 1));
        cmdargv[0] = ld_name;
        cmdargv[1] = OBJECT_FORMAT;
        cmdargv[2] = "-o";
        cmdargv[3] = output;
        cmdargv[4] = tempoutput;
        
        cnt = 0;
        if (extralist) {
        struct setnode *n;
        for (n = extralist; n; n = n->next)
            cmdargv[6 + cnt++] = n->secname;
        }
    
        cmdargv[5 + cnt] = "-T";
        cmdargv[6 + cnt] = ldscriptname;
        cmdargv[7 + cnt] = do_verbose;
        cmdargv[8 + cnt] = NULL;

        docommand_ld(ld_name, cmdargv);
#endif
    }
    else
    {
        argallocs += 10;
        cmdargv = xmalloc(sizeof(char *) * (argallocs + 1));
        cmdargv[0] = ld_name;
        cmdargv[1] = OBJECT_FORMAT;
        cmdargv[2] = "-r";
        cmdargv[3] = "-o";
        cmdargv[4] = output;
        cmdargv[5] = tempoutput;

        cnt = 0;
        if (extralist) {
        struct setnode *n;
        for (n = extralist; n; n = n->next)
            cmdargv[6 + cnt++] = n->secname;
        }
    
        cmdargv[6 + cnt] = "-T";
        cmdargv[7 + cnt] = ldscriptname;
        cmdargv[8 + cnt] = do_verbose;
        cmdargv[9 + cnt] = NULL;

        docommand_ld(ld_name, cmdargv);
    }
#else
#ifdef OBJECT_FORMAT_EXTRA_FINAL
    if (incremental == 0)
    {
        argallocs += 13;
        cmdargv = xmalloc(sizeof(char *) * (argallocs + 1));
        cmdargv[0] = ld_name;
        cmdargv[1] = OBJECT_FORMAT;
        cmdargv[2] = OBJECT_FORMAT_EXTRA_FINAL;
        cmdargv[3] = "-r";
        cmdargv[4] = "-o";
        cmdargv[5] = output;
        cmdargv[6] = tempoutput;

        cnt = 0;
        if (extralist) {
        struct setnode *n;
        for (n = extralist; n; n = n->next)
            cmdargv[6 + cnt++] = n->secname;
        }

        cmdargv[7 + cnt] = "-T";
        cmdargv[8 + cnt] = ldscriptname;
        /* The program is complete: allocate its common symbols in .bss, as
           the AROS loaders and elf2hunk cannot. */
        cmdargv[9 + cnt] = "-d";
        /* ... and place the members of its section groups like any other
           section, so that the script merges them. */
        if (ld_has_force_group_allocation(ld_name))
            cmdargv[10 + cnt++] = "--force-group-allocation";
        cmdargv[10 + cnt] = do_verbose;
        cmdargv[11 + cnt] = NULL;

        docommand_ld(ld_name, cmdargv);
    }
    else
#endif
    {
        argallocs += 12;
        cmdargv = xmalloc(sizeof(char *) * (argallocs + 1));
        cmdargv[0] = ld_name;
        cmdargv[1] = OBJECT_FORMAT;
        cmdargv[2] = "-r";
        cmdargv[3] = "-o";
        cmdargv[4] = output;
        cmdargv[5] = tempoutput;

        cnt = 0;
        if (extralist) {
        struct setnode *n;
        for (n = extralist; n; n = n->next)
            cmdargv[6 + cnt++] = n->secname;
        }

        {
        int li;
        for (li = 0; li < libargc; li++)
            cmdargv[6 + cnt++] = libargv[li];
        }

        cmdargv[6 + cnt] = "-T";
        cmdargv[7 + cnt] = ldscriptname;
        /* A final link allocates the program's common symbols in .bss, as
           the AROS loaders and elf2hunk cannot. -Ur output is linked again,
           so it keeps them common. */
        if (incremental == 0)
        {
            cmdargv[8 + cnt++] = "-d";
            /* A relocatable link keeps every member of a section group
               (the per-function sections of C++ inline functions and
               templates) as a section of its own, which the loader then
               has to treat as a separate hunk. In a complete program they
               are placed like any other section, so the script merges
               them. */
            if (ld_has_force_group_allocation(ld_name))
                cmdargv[8 + cnt++] = "--force-group-allocation";
        }
        cmdargv[8 + cnt] = do_verbose;
        cmdargv[9 + cnt] = NULL;

        docommand_ld(ld_name, cmdargv);
    }
#endif

    if (incremental != 0)
        return set_os_and_abi(output) ? EXIT_SUCCESS : EXIT_FAILURE;
        
    if (!ignore_undefined_symbols && check_and_print_undefined_symbols(output))
    {
        remove(output);
        return EXIT_FAILURE;
    }

    chmod(output, 0766);

    if (strip_all)
    {
        docommandlp(strip_name, strip_name, "--strip-unneeded", output, NULL);
    }

    if (!set_os_and_abi(output))
    {
        remove(output);
        return EXIT_FAILURE;
    }

    return 0;
}
