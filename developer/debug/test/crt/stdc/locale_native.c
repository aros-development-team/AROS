/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The native locale: what setlocale(LC_ALL, "") selects from the Locale
    preferences, and that the C locale stays independent of it.

    locale_native [name decimal-point day-0-utf8-hex]
      With arguments, checks that "" selects the locale called name, that
      its decimal point is decimal-point, and that %A of a Sunday in UTF-8
      is the given hex bytes. Returns 5 on a mismatch.
*/

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "  ok  " : "  FAIL", what);
    if(!ok)
        failures++;
}

static void hexstr(const char *s, char *out)
{
    for(; *s; s++, out += 2)
        sprintf(out, "%02x", (unsigned char) * s);
    *out = '\0';
}

int main(int argc, char **argv)
{
    struct tm sunday = { 0 };
    char buf[128], hex[260], numbuf[32];
    const char *name, *ctype;
    double d;

    sunday.tm_year = 126;
    sunday.tm_mon = 10;
    sunday.tm_mday = 29;
    sunday.tm_wday = 0;

    /* Startup is C, whatever the preferences say */
    check(strcmp(setlocale(LC_ALL, NULL), "C") == 0, "starts in C");
    strftime(buf, sizeof(buf), "%A %B", &sunday);
    check(strcmp(buf, "Sunday November") == 0, "C names in C");
    snprintf(numbuf, sizeof(numbuf), "%.1f", 1.5);
    check(strcmp(numbuf, "1.5") == 0, "C decimal point in C");

    name = setlocale(LC_ALL, "");
    printf("setlocale(LC_ALL, \"\") = %s\n", name ? name : "(null)");
    if(!name)
        return 5;
    ctype = setlocale(LC_CTYPE, NULL);
    printf("  LC_CTYPE   = %s\n", ctype);
    printf("  LC_TIME    = %s\n", setlocale(LC_TIME, NULL));
    printf("  MB_CUR_MAX = %d\n", (int)MB_CUR_MAX);
    printf("  decimal_point = \"%s\" thousands_sep = \"%s\" currency = \"%s\"\n",
           localeconv()->decimal_point, localeconv()->thousands_sep,
           localeconv()->currency_symbol);
    strftime(buf, sizeof(buf), "%a %A %b %B %p", &sunday);
    hexstr(buf, hex);
    printf("  strftime   = %s (%s)\n", buf, hex);
    snprintf(numbuf, sizeof(numbuf), "%.1f", 1.5);
    printf("  printf %%.1f = %s\n", numbuf);
    snprintf(buf, sizeof(buf), "1%s25", localeconv()->decimal_point);
    d = strtod(buf, NULL);
    check(d == 1.25, "strtod reads the locale's decimal point");

    if(argc > 3) {
        check(strcmp(name, argv[1]) == 0 || strcmp(setlocale(LC_TIME, NULL), argv[1]) == 0,
              "native name");
        check(strcmp(localeconv()->decimal_point, argv[2]) == 0, "native decimal point");

        /* Day names in UTF-8, whatever the native codeset */
        if(setlocale(LC_CTYPE, "C.UTF-8")) {
            strftime(buf, sizeof(buf), "%A", &sunday);
            hexstr(buf, hex);
            printf("  %%A in C.UTF-8 = %s\n", hex);
            check(strcmp(hex, argv[3]) == 0, "native day name converted to UTF-8");
        }
    }

    /* Back to C: everything is C again */
    setlocale(LC_ALL, "C");
    strftime(buf, sizeof(buf), "%A", &sunday);
    check(strcmp(buf, "Sunday") == 0, "C names after returning to C");
    snprintf(numbuf, sizeof(numbuf), "%.1f", 1.5);
    check(strcmp(numbuf, "1.5") == 0, "C decimal point after returning to C");

    printf("%s\n", failures ? "FAILED" : "passed");
    return failures ? 5 : 0;
}
