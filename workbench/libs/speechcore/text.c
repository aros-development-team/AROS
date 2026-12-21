/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */

/*
 * SCNormaliseText(): numbers, money, times, dates, units, symbols, acronyms
 * and abbreviations written out as words, then the rest folded to the
 * printable ASCII the translator reads. translator.library reads digits one
 * at a time and drops symbols, so "£20" would come out as "two zero".
 *
 * This is narrator-ts 0.3.0's narrator-ts/text in C. The rules are the same
 * regular expressions in the same order, run by text_regex.c, and
 * developer/debug/test/speech/expand.tsv is the specification all three
 * ports are tested against. Where this one differs, it is because it folds
 * Unicode before the rules rather than after: fullwidth digits, for one,
 * are read as a number here.
 */

#include "speechcore.h"
#include "text_internal.h"

#include <string.h>

/* The markers as pattern text. */
#define POUND       "\x80"
#define EURO        "\x81"
#define YEN         "\x82"
#define DEGREE      "\x83"
#define CELSIUS     "\x84"
#define FAHRENHEIT  "\x85"
#define ENDASH      "\x8d"
#define EMDASH      "\x8e"
#define FRACTIONS   "\x90-\x99"
#define SYMBOLS     "\x80-\x8c"

/* Room for one compiled rule at a time, carved from the caller's buffer. */
#define ARENA_SIZE  16384U

struct Out
{
    char *at, *end;
    int full;
};

static void Put(struct Out *o, const char *s, size_t n)
{
    if ((size_t)(o->end - o->at) < n)
    {
        o->full = 1;
        return;
    }
    memcpy(o->at, s, n);
    o->at += n;
}

static void Puts(struct Out *o, const char *s)
{
    Put(o, s, strlen(s));
}

/* ------------------------------------------------------------ numbers */

static const char *const Ones[] = {
    "zero", "one", "two", "three", "four", "five", "six", "seven", "eight",
    "nine", "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen",
    "sixteen", "seventeen", "eighteen", "nineteen"
};
static const char *const Tens[] = {
    "", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy",
    "eighty", "ninety"
};
static const char *const Scales[] = {
    "", " thousand", " million", " billion", " trillion", " quadrillion"
};

/* Digits one at a time, zero as "oh", as phone numbers are read. */
static void Digits(struct Out *o, const char *s, size_t n)
{
    size_t i;
    int first = 1;
    for (i = 0; i < n; ++i)
    {
        if (s[i] < '0' || s[i] > '9')
            continue;
        if (!first)
            Puts(o, " ");
        Puts(o, s[i] == '0' ? "oh" : Ones[s[i] - '0']);
        first = 0;
    }
}

static void Below1000(struct Out *o, unsigned n)
{
    unsigned r = n % 100;
    if (n >= 100)
    {
        Puts(o, Ones[n / 100]);
        Puts(o, " hundred");
        if (r != 0)
            Puts(o, " ");
    }
    if (r == 0)
        return;
    if (r < 20)
        Puts(o, Ones[r]);
    else
    {
        Puts(o, Tens[r / 10]);
        if (r % 10 != 0)
        {
            Puts(o, " ");
            Puts(o, Ones[r % 10]);
        }
    }
}

static void Cardinal(struct Out *o, uint64_t n)
{
    unsigned groups[6];
    int count = 0, i, first = 1;
    if (n == 0)
    {
        Puts(o, "zero");
        return;
    }
    while (n > 0)
    {
        groups[count++] = (unsigned)(n % 1000);
        n /= 1000;
    }
    for (i = count - 1; i >= 0; --i)
    {
        if (groups[i] == 0)
            continue;
        if (!first)
            Puts(o, " ");
        Below1000(o, groups[i]);
        Puts(o, Scales[i]);
        first = 0;
    }
}

/* A decimal string, commas allowed: as a number up to 999 quadrillion,
   digit by digit past that. */
static void CardinalText(struct Out *o, const char *s, size_t n)
{
    uint64_t v = 0;
    size_t i, digits = 0;
    for (i = 0; i < n; ++i)
        if (s[i] >= '0' && s[i] <= '9')
        {
            if (digits > 0 || s[i] != '0')
                ++digits;
            v = v * 10 + (uint64_t)(s[i] - '0');
            if (digits > 18)
            {
                Digits(o, s, n);
                return;
            }
        }
    Cardinal(o, v);
}

static void Ordinal(struct Out *o, uint64_t n)
{
    static const char *const special[][2] = {
        { "zero", "zeroth" }, { "one", "first" }, { "two", "second" },
        { "three", "third" }, { "five", "fifth" }, { "eight", "eighth" },
        { "nine", "ninth" }, { "twelve", "twelfth" }
    };
    char buffer[320];
    struct Out b;
    char *last;
    size_t i, length;
    b.at = buffer;
    b.end = buffer + sizeof(buffer) - 1;
    b.full = 0;
    Cardinal(&b, n);
    *b.at = 0;
    last = strrchr(buffer, ' ');
    last = last == NULL ? buffer : last + 1;
    Put(o, buffer, (size_t)(last - buffer));
    for (i = 0; i < sizeof(special) / sizeof(special[0]); ++i)
        if (strcmp(last, special[i][0]) == 0)
        {
            Puts(o, special[i][1]);
            return;
        }
    length = strlen(last);
    if (length > 0 && last[length - 1] == 'y')
    {
        Put(o, last, length - 1);
        Puts(o, "ieth");
        return;
    }
    Puts(o, last);
    Puts(o, "th");
}

static void Year(struct Out *o, unsigned n)
{
    if ((n >= 2000 && n <= 2009) || n % 1000 == 0)
        Cardinal(o, n);
    else if (n % 100 == 0)
    {
        Cardinal(o, n / 100);
        Puts(o, " hundred");
    }
    else
    {
        Cardinal(o, n / 100);
        Puts(o, n % 100 < 10 ? " oh " : " ");
        Cardinal(o, n % 100);
    }
}

/* "3.14" as "three point one four"; whole may be empty for ".5". */
static void Decimal(struct Out *o, const char *whole, size_t wn,
                    const char *fraction, size_t fn)
{
    size_t i;
    if (wn > 0)
    {
        CardinalText(o, whole, wn);
        Puts(o, " ");
    }
    Puts(o, "point");
    for (i = 0; i < fn; ++i)
    {
        Puts(o, " ");
        Puts(o, Ones[fraction[i] - '0']);
    }
}

static const char *const LetterNames[26] = {
    "ay", "bee", "see", "dee", "ee", "eff", "jee", "aitch", "eye", "jay",
    "kay", "el", "em", "en", "oh", "pee", "cue", "ar", "ess", "tee", "you",
    "vee", "double you", "ex", "why", "zee"
};

static void Spell(struct Out *o, const char *s, size_t n)
{
    size_t i;
    int first = 1;
    for (i = 0; i < n; ++i)
    {
        char c = s[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        if (c < 'A' || c > 'Z')
            continue;
        if (!first)
            Puts(o, " ");
        Puts(o, LetterNames[c - 'A']);
        first = 0;
    }
}

/* --------------------------------------------------------------- rules */

struct Text
{
    const char *s;
    const struct TRMatch *m;
};

static int Had(const struct Text *t, int g)
{
    return t->m->group_start[g] != SIZE_MAX;
}

static const char *G(const struct Text *t, int g)
{
    return Had(t, g) ? t->s + t->m->group_start[g] : "";
}

static size_t GLen(const struct Text *t, int g)
{
    return Had(t, g) ? t->m->group_end[g] - t->m->group_start[g] : 0;
}

static unsigned GNum(const struct Text *t, int g)
{
    unsigned v = 0;
    size_t i, n = GLen(t, g);
    const char *s = G(t, g);
    for (i = 0; i < n; ++i)
        if (s[i] >= '0' && s[i] <= '9' && v < 100000000U)
            v = v * 10 + (unsigned)(s[i] - '0');
    return v;
}

static void Keep(struct Out *o, const struct Text *t)
{
    Put(o, t->s + t->m->start, t->m->end - t->m->start);
}

typedef void (*Handler)(struct Out *o, const struct Text *t);

static void Space(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, " ");
}

static void NumberWord(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, " number ");
}

static const char *const FractionWords[TX_FRACTIONS][2] = {
    { "a half", "one half" }, { "a third", "one third" },
    { "two thirds", "two thirds" }, { "a quarter", "one quarter" },
    { "three quarters", "three quarters" }, { "a fifth", "one fifth" },
    { "an eighth", "one eighth" }, { "three eighths", "three eighths" },
    { "five eighths", "five eighths" }, { "seven eighths", "seven eighths" }
};

static void Fraction(struct Out *o, const struct Text *t)
{
    unsigned f = (uint8_t)G(t, 2)[0] - TX_HALF;
    Puts(o, " ");
    if (Had(t, 1))
    {
        CardinalText(o, G(t, 1), GLen(t, 1));
        Puts(o, " and ");
        Puts(o, FractionWords[f][0]);
    }
    else
        Puts(o, FractionWords[f][1]);
    Puts(o, " ");
}

static void Abbreviation(struct Out *o, const struct Text *t)
{
    static const char *const map[][2] = {
        { "Mr", "Mister" }, { "Mrs", "Missus" }, { "Ms", "Miz" },
        { "Dr", "Doctor" }, { "Prof", "Professor" }, { "Jr", "Junior" },
        { "Sr", "Senior" }, { "Mt", "Mount" }, { "approx", "approximately" },
        { "vs", "versus" }
    };
    size_t i, n = GLen(t, 1);
    for (i = 0; i < sizeof(map) / sizeof(map[0]); ++i)
        if (strlen(map[i][0]) == n && memcmp(map[i][0], G(t, 1), n) == 0)
        {
            Puts(o, map[i][1]);
            return;
        }
    Keep(o, t);
}

static void Versus(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, "versus");
}

static void ForExample(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, "for example");
}

static void ThatIs(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, "that is");
}

static void EtCetera(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, "et cetera");
}

static void EtCeteraEnd(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, "et cetera.");
}

static void NumberAbbreviation(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, "number ");
}

static void SpellMatch(struct Out *o, const struct Text *t)
{
    Puts(o, " ");
    Spell(o, t->s + t->m->start, t->m->end - t->m->start);
    Puts(o, " ");
}

/* Dots read as " dot " and nothing else touched. */
static void Dotted(struct Out *o, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (s[i] == '.')
            Puts(o, " dot ");
        else
            Put(o, s + i, 1);
}

static void Email(struct Out *o, const struct Text *t)
{
    const char *s = t->s + t->m->start;
    size_t n = t->m->end - t->m->start;
    const char *at = memchr(s, '@', n);
    Puts(o, " ");
    Dotted(o, s, (size_t)(at - s));
    Puts(o, " at ");
    Dotted(o, at + 1, n - (size_t)(at + 1 - s));
    Puts(o, " ");
}

static void Url(struct Out *o, const struct Text *t)
{
    const char *path = G(t, 2);
    size_t n = GLen(t, 2), keep = n, i;
    while (keep > 0 && strchr(".,;:!?)", path[keep - 1]) != NULL)
        --keep;
    Puts(o, " ");
    Dotted(o, G(t, 1), GLen(t, 1));
    for (i = 0; i < keep; ++i)
    {
        switch (path[i])
        {
        case '/': Puts(o, " slash "); break;
        case '.': Puts(o, " dot "); break;
        case '-': Puts(o, " dash "); break;
        case '_': Puts(o, " underscore "); break;
        default: Put(o, path + i, 1);
        }
    }
    Puts(o, " ");
    Put(o, path + keep, n - keep);
}

static const char *const Months[12] = {
    "January", "February", "March", "April", "May", "June", "July",
    "August", "September", "October", "November", "December"
};

static void IsoDate(struct Out *o, const struct Text *t)
{
    unsigned month = GNum(t, 2), day = GNum(t, 3);
    if (month < 1 || month > 12 || day < 1 || day > 31)
    {
        Keep(o, t);
        return;
    }
    Puts(o, " ");
    Puts(o, Months[month - 1]);
    Puts(o, " ");
    Ordinal(o, day);
    Puts(o, ", ");
    Year(o, GNum(t, 1));
    Puts(o, " ");
}

static void AmPm(struct Out *o, const char *letter)
{
    char am[2];
    am[0] = letter[0];
    am[1] = 'M';
    Spell(o, am, 2);
}

static void Time(struct Out *o, const struct Text *t)
{
    unsigned hour = GNum(t, 1), minute = GNum(t, 2);
    int ampm = Had(t, 4);
    if (hour > 24 || minute > 59)
    {
        Keep(o, t);
        return;
    }
    Puts(o, " ");
    Cardinal(o, hour);
    if (minute == 0 && !ampm)
        Puts(o, hour <= 12 ? " o'clock" : " hundred");
    else if (minute != 0)
    {
        Puts(o, minute < 10 ? " oh " : " ");
        Cardinal(o, minute);
    }
    if (ampm)
    {
        Puts(o, " ");
        AmPm(o, G(t, 4));
    }
    if (Had(t, 3))
    {
        Puts(o, " and ");
        Cardinal(o, GNum(t, 3));
        Puts(o, " seconds");
    }
    Puts(o, " ");
}

static void HourAmPm(struct Out *o, const struct Text *t)
{
    Puts(o, " ");
    Cardinal(o, GNum(t, 1));
    Puts(o, " ");
    AmPm(o, G(t, 2));
    Puts(o, " ");
}

struct Currency
{
    uint8_t symbol;
    const char *one, *many, *cent, *cents;
};

static const struct Currency Currencies[] = {
    { '$', "dollar", "dollars", "cent", "cents" },
    { TX_POUND, "pound", "pounds", "penny", "pence" },
    { TX_EURO, "euro", "euros", "cent", "cents" },
    { TX_YEN, "yen", "yen", NULL, NULL }
};

static const char *ScaleWord(const char *s, size_t n)
{
    if (n == 1)
        return s[0] == 'k' || s[0] == 'K' ? "thousand" : "million";
    if (n == 2)
        return "billion";
    return NULL;
}

static int IsZero(const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (s[i] >= '1' && s[i] <= '9')
            return 0;
    return 1;
}

static int IsOne(const char *s, size_t n)
{
    size_t i;
    int ones = 0;
    for (i = 0; i < n; ++i)
    {
        if (s[i] == '1')
            ++ones;
        else if (s[i] >= '2' && s[i] <= '9')
            return 0;
        else if (s[i] == '0' && ones > 0)
            return 0;
    }
    return ones == 1;
}

static void Money(struct Out *o, const struct Text *t)
{
    const struct Currency *c = Currencies;
    size_t i;
    for (i = 0; i < sizeof(Currencies) / sizeof(Currencies[0]); ++i)
        if (Currencies[i].symbol == (uint8_t)G(t, 1)[0])
            c = &Currencies[i];
    Puts(o, " ");
    if (Had(t, 4))
    {
        const char *scale = ScaleWord(G(t, 4), GLen(t, 4));
        if (Had(t, 3))
            Decimal(o, G(t, 2), GLen(t, 2), G(t, 3), GLen(t, 3));
        else
            CardinalText(o, G(t, 2), GLen(t, 2));
        Puts(o, " ");
        if (scale != NULL)
            Puts(o, scale);
        else
            Put(o, G(t, 4), GLen(t, 4));
        Puts(o, " ");
        Puts(o, c->many);
    }
    else if (Had(t, 3) && c->cent == NULL)
    {
        Decimal(o, G(t, 2), GLen(t, 2), G(t, 3), GLen(t, 3));
        Puts(o, " ");
        Puts(o, c->many);
    }
    else
    {
        unsigned minor = 0;
        int has_minor = Had(t, 3);
        const char *major = G(t, 2);
        size_t major_n = GLen(t, 2);
        if (has_minor)
        {
            const char *f = G(t, 3);
            minor = (unsigned)(f[0] - '0') * 10 +
                    (GLen(t, 3) > 1 ? (unsigned)(f[1] - '0') : 0);
        }
        if (!IsZero(major, major_n) || !has_minor || minor == 0)
        {
            CardinalText(o, major, major_n);
            Puts(o, " ");
            Puts(o, IsOne(major, major_n) ? c->one : c->many);
            if (has_minor && minor != 0)
                Puts(o, " and ");
        }
        if (has_minor && minor != 0)
        {
            Cardinal(o, minor);
            Puts(o, " ");
            Puts(o, minor == 1 ? c->cent : c->cents);
        }
    }
    Puts(o, " ");
}

static void Pence(struct Out *o, const struct Text *t)
{
    Puts(o, " ");
    CardinalText(o, G(t, 1), GLen(t, 1));
    Puts(o, GLen(t, 1) == 1 && G(t, 1)[0] == '1' ? " penny " : " pence ");
}

static void Percent(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, " percent ");
}

static uint64_t Plain(const char *s, size_t n)
{
    uint64_t v = 0;
    size_t i;
    for (i = 0; i < n; ++i)
        if (s[i] >= '0' && s[i] <= '9')
            v = v * 10 + (uint64_t)(s[i] - '0');
    return v;
}

static void OrdinalMatch(struct Out *o, const struct Text *t)
{
    Puts(o, " ");
    Ordinal(o, Plain(G(t, 1), GLen(t, 1)));
    Puts(o, " ");
}

static const char *const Units[][3] = {
    { "km/h", "kilometers per hour", "kilometers per hour" },
    { "kHz", "kilohertz", "kilohertz" }, { "MHz", "megahertz", "megahertz" },
    { "GHz", "gigahertz", "gigahertz" }, { "Hz", "hertz", "hertz" },
    { "kph", "kilometers per hour", "kilometers per hour" },
    { "mph", "miles per hour", "miles per hour" },
    { "lbs", "pound", "pounds" }, { "km", "kilometer", "kilometers" },
    { "cm", "centimeter", "centimeters" }, { "mm", "millimeter", "millimeters" },
    { "kg", "kilogram", "kilograms" }, { "mg", "milligram", "milligrams" },
    { "lb", "pound", "pounds" }, { "oz", "ounce", "ounces" },
    { "ml", "milliliter", "milliliters" }, { "ft", "foot", "feet" },
    { "kB", "kilobyte", "kilobytes" }, { "KB", "kilobyte", "kilobytes" },
    { "MB", "megabyte", "megabytes" }, { "GB", "gigabyte", "gigabytes" },
    { "TB", "terabyte", "terabytes" }, { "ms", "millisecond", "milliseconds" },
    { "hrs", "hour", "hours" }, { "hr", "hour", "hours" },
    { DEGREE "C", "degree Celsius", "degrees Celsius" },
    { DEGREE "F", "degree Fahrenheit", "degrees Fahrenheit" },
    { CELSIUS, "degree Celsius", "degrees Celsius" },
    { FAHRENHEIT, "degree Fahrenheit", "degrees Fahrenheit" },
    { DEGREE, "degree", "degrees" }, { "x", "times", "times" }
};

static void Unit(struct Out *o, const struct Text *t)
{
    size_t i, n = GLen(t, 3);
    int one = GLen(t, 1) == 1 && G(t, 1)[0] == '1' && !Had(t, 2);
    Put(o, G(t, 1), GLen(t, 1));
    Put(o, G(t, 2), GLen(t, 2));
    Puts(o, " ");
    for (i = 0; i < sizeof(Units) / sizeof(Units[0]); ++i)
        if (strlen(Units[i][0]) == n && memcmp(Units[i][0], G(t, 3), n) == 0)
        {
            Puts(o, Units[i][one ? 1 : 2]);
            break;
        }
    Puts(o, " ");
}

static void Thousands(struct Out *o, const struct Text *t)
{
    Puts(o, " ");
    CardinalText(o, G(t, 1), GLen(t, 1));
    Puts(o, " thousand ");
}

static void Version(struct Out *o, const struct Text *t)
{
    const char *s = t->s + t->m->start, *end = t->s + t->m->end, *dot;
    Puts(o, " ");
    for (;;)
    {
        dot = memchr(s, '.', (size_t)(end - s));
        CardinalText(o, s, (size_t)((dot != NULL ? dot : end) - s));
        if (dot == NULL)
            break;
        Puts(o, " point ");
        s = dot + 1;
    }
    Puts(o, " ");
}

static void YearRange(struct Out *o, const struct Text *t)
{
    unsigned from = GNum(t, 1), to = GNum(t, 2);
    if (GLen(t, 2) == 2)
        to = from / 100 * 100 + to;
    Puts(o, " ");
    Year(o, from);
    Puts(o, " to ");
    Year(o, to);
    Puts(o, " ");
}

/* Runs of digit groups: a phone number, a range, or left alone. */
static void Numbers(struct Out *o, const struct Text *t)
{
    const char *s = t->s + t->m->start, *end = t->s + t->m->end, *p;
    const char *group[32];
    size_t length[32], groups = 0, total = 0, i;
    int hyphen = memchr(s, '-', (size_t)(end - s)) != NULL;
    int phone;

    for (p = s; p < end && groups < 32;)
    {
        if (*p < '0' || *p > '9')
        {
            ++p;
            continue;
        }
        group[groups] = p;
        while (p < end && *p >= '0' && *p <= '9')
            ++p;
        length[groups] = (size_t)(p - group[groups]);
        total += length[groups++];
    }
    phone = Had(t, 1) || s[0] == '(' ||
            (length[0] >= 3 && group[0][0] == '0') ||
            (hyphen && (groups >= 3 || total >= 7));
    if (phone)
    {
        Puts(o, " ");
        if (Had(t, 1))
            Puts(o, "plus, ");
        for (i = 0; i < groups; ++i)
        {
            if (i > 0)
                Puts(o, ", ");
            Digits(o, group[i], length[i]);
        }
        Puts(o, " ");
    }
    else if (hyphen && groups == 2)
    {
        const char *dash = memchr(s, '-', (size_t)(end - s));
        const char *a = s, *b = dash;
        while (a < b && *a == ' ')
            ++a;
        while (b > a && b[-1] == ' ')
            --b;
        Puts(o, " ");
        Put(o, a, (size_t)(b - a));
        Puts(o, " to ");
        Put(o, group[1], length[1]);
        Puts(o, " ");
    }
    else
        Keep(o, t);
}

static void To(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, " to ");
}

static void Minus(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, "minus ");
}

static void PlainNumber(struct Out *o, const struct Text *t)
{
    const char *n = G(t, 1);
    size_t len = GLen(t, 1), digits = 0, i;
    int commas = memchr(n, ',', len) != NULL;
    for (i = 0; i < len; ++i)
        if (n[i] != ',')
            ++digits;
    Puts(o, " ");
    if (Had(t, 2))
        Decimal(o, n, len, G(t, 2), GLen(t, 2));
    else if (!commas && digits > 1 && n[0] == '0')
        Digits(o, n, len);
    else if (digits > 18)
        Digits(o, n, len);
    else if (!commas && digits == 4 && Plain(n, len) >= 1100 &&
             Plain(n, len) <= 2099)
        Year(o, (unsigned)Plain(n, len));
    else
        Cardinal(o, Plain(n, len));
    Puts(o, " ");
}

static void PointNumber(struct Out *o, const struct Text *t)
{
    Puts(o, " ");
    Decimal(o, "", 0, G(t, 1), GLen(t, 1));
    Puts(o, " ");
}

static void Symbol(struct Out *o, const struct Text *t)
{
    static const char *const marked[] = {
        "euros", "yen", "degrees", NULL, NULL, "copyright", "registered",
        "trademark", "times", "divided by", "plus or minus", "section"
    };
    uint8_t c = (uint8_t)t->s[t->m->start];
    const char *word = NULL;
    switch (c)
    {
    case '&': word = "and"; break;
    case '@': word = "at"; break;
    case '+': word = "plus"; break;
    case '=': word = "equals"; break;
    case '%': word = "percent"; break;
    case '$': word = "dollars"; break;
    case '/': word = "slash"; break;
    case TX_POUND: word = "pounds"; break;
    default:
        if (c > TX_POUND && c <= TX_SECTION)
            word = marked[c - TX_EURO];
    }
    if (word == NULL)
    {
        Keep(o, t);
        return;
    }
    Puts(o, " ");
    Puts(o, word);
    Puts(o, " ");
}

struct Rule
{
    const char *pattern;
    Handler handler;
};

#define NUMBER "\\d{1,3}(?:,\\d{3})+|\\d+"

/* expand.ts's RULES, in order, bar the two its Unicode folding replaces. */
static const struct Rule Rules[] = {
    { "#(?=\\s*\\d)", NumberWord },
    { "(\\d+)?\\s?([" FRACTIONS "])", Fraction },

    /* Abbreviations, before their full stops can end a sentence. */
    { "\\b(Mr|Mrs|Ms|Dr|Prof|Jr|Sr|Mt|approx|vs)\\.(?=\\s|$)", Abbreviation },
    { "\\bvs\\b", Versus },
    { "\\b[Ee]\\.g\\.", ForExample },
    { "\\b[Ii]\\.e\\.", ThatIs },
    { "\\betc\\.(?=\\s+[a-z,]|,)", EtCetera },
    { "\\betc\\.", EtCeteraEnd },
    { "\\bNo\\.\\s?(?=\\d)", NumberAbbreviation },
    { "\\b(?:[A-Za-z]\\.){2,}(?=\\s|$|[,;:!?])", SpellMatch },

    /* Addresses, before their dots and digits are read as sentence ends
       and numbers. */
    { "[\\w.+-]+@[\\w-]+(?:\\.[\\w-]+)+", Email },
    { "\\b(?:https?://)?(?:www\\.)?((?:[A-Za-z0-9-]+\\.)+"
      "(?:com|org|net|io|dev|app|info|edu|gov|uk|co|de|fr|eu|us|ca|au|me|tv))"
      "\\b(/\\S*)?", Url },

    /* Dates and times. */
    { "\\b(\\d{4})-(\\d{2})-(\\d{2})\\b", IsoDate },
    { "\\b(\\d{1,2}):(\\d{2})(?::(\\d{2}))?"
      "(?:\\s?([AaPp])\\.?[Mm]\\.?(?![A-Za-z]))?(?!\\d)", Time },
    { "\\b(\\d{1,2})\\s?([AaPp])\\.?[Mm]\\.?(?![A-Za-z])", HourAmPm },

    /* Money. */
    { "([$" POUND EURO YEN "])\\s?(" NUMBER ")(?:\\.(\\d+))?"
      "(?:\\s?(k|K|m|M|bn|thousand|million|billion|trillion)\\b)?", Money },
    { "\\b(\\d+)p\\b", Pence },

    /* Numbers with something attached. */
    { "(?<=\\d)\\s?%", Percent },
    { "\\b(" NUMBER ")(st|nd|rd|th)\\b", OrdinalMatch },
    { "\\b(" NUMBER ")(\\.\\d+)?\\s?(km/h|kHz|MHz|GHz|Hz|kph|mph|lbs|km|cm|mm|"
      "kg|mg|lb|oz|ml|ft|kB|KB|MB|GB|TB|ms|hrs|hr|" DEGREE "C|" DEGREE "F|"
      CELSIUS "|" FAHRENHEIT "|" DEGREE "|x)(?![A-Za-z])", Unit },
    { "\\b(\\d+)k\\b", Thousands },

    /* Runs of numbers: versions, year ranges, phone numbers, then ranges. */
    { "\\b\\d+(?:\\.\\d+){2,}\\b", Version },
    { "\\b(1[1-9]\\d\\d|20\\d\\d)\\s?[-" ENDASH EMDASH "]\\s?"
      "(1[1-9]\\d\\d|20\\d\\d|\\d\\d)\\b", YearRange },
    { "(?<![\\w.])(\\+\\s?)?(?:\\(\\d+\\)\\s?)?\\d+(?:[- ]\\d+)+(?![\\w.])", Numbers },
    { "(?<=\\d)\\s?[" ENDASH EMDASH "]\\s?(?=\\d)", To },
    { "(?<![\\w.])-(?=\\d)", Minus },

    /* A letter stuck to a number: "A4", "4K", "3D", "MP3". */
    { "\\b([A-Z])(?=\\d)", SpellMatch },
    { "(?<=\\d)([A-Za-z])\\b", SpellMatch },
    { "(?<=[A-Za-z])(?=\\d)|(?<=\\d)(?=[A-Za-z])", Space },

    /* Plain numbers. */
    { "(?<![\\d.])(" NUMBER ")(?:\\.(\\d+))?(?!\\d)", PlainNumber },
    { "(?<![\\w.])\\.(\\d+)", PointNumber },

    /* Symbols the translator would drop. */
    { "[&@+=%$/" SYMBOLS "]", Symbol },
};

/* Matching steps one rule may take over a text: linear in its length, so
   no input makes a rule slow. Real text uses a small fraction; past it, the
   rest of the text is left as it is. */
#ifndef TX_STEPS_PER_BYTE
#define TX_STEPS_PER_BYTE 64UL
#endif

static unsigned long Budget(size_t length)
{
    return 4096UL + TX_STEPS_PER_BYTE * (unsigned long)length;
}

/* Every match of pattern in in, as String.prototype.replace with a global
   regular expression does it. */
static int Apply(const struct TRNode *pattern, Handler handler,
                 const char *in, size_t length, struct Out *o)
{
    unsigned long budget = Budget(length);
    size_t pos = 0, last = 0;
    struct TRMatch m;
    struct Text t;
    t.s = in;
    t.m = &m;
    while (pos <= length)
    {
        if (!TRMatchAt(pattern, (const uint8_t *)in, length, pos, &m, &budget))
        {
            ++pos;
            continue;
        }
        Put(o, in + last, m.start - last);
        handler(o, &t);
        last = m.end;
        pos = m.end > m.start ? m.end : m.end + 1;
    }
    if (last < length)
        Put(o, in + last, length - last);
    return o->full ? -1 : 0;
}

/* ------------------------------------------------------- acronyms, clean */

static const char *const SayAsWords[] = {
    "OK", "RAM", "ROM", "LAN", "WAN", "PIN", "SIM", "GIF", "DOS"
};
static const char *const CommonWords[] = {
    "A", "I", "AM", "AN", "AS", "AT", "BE", "BY", "DO", "GO", "HE", "IF",
    "IN", "IS", "IT", "ME", "MY", "NO", "OF", "ON", "OR", "SO", "TO", "UP",
    "WE", "ALL", "AND", "ANY", "ARE", "BIG", "BUT", "CAN", "DID", "FOR",
    "GET", "GOT", "HAD", "HAS", "HER", "HIM", "HIS", "HOW", "ITS", "LET",
    "MAY", "NEW", "NOT", "NOW", "OFF", "OLD", "ONE", "OUR", "OUT", "OWN",
    "PUT", "SAY", "SEE", "SHE", "THE", "TOO", "TWO", "USE", "WAS", "WAY",
    "WHO", "WHY", "YES", "YET", "YOU"
};

static int InList(const char *const *list, size_t count, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < count; ++i)
        if (strlen(list[i]) == n && memcmp(list[i], s, n) == 0)
            return 1;
    return 0;
}

static int Shouting(const char *s, size_t n)
{
    size_t i, letters = 0, upper = 0;
    for (i = 0; i < n; ++i)
    {
        if (s[i] >= 'A' && s[i] <= 'Z')
            ++upper;
        if ((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))
            ++letters;
    }
    return letters >= 8 && upper * 10 > letters * 8;
}

/* Acronyms are spelled out, unless the text is in capitals throughout,
   where they are just words. */
static int Acronyms(const struct TRNode *pattern, const char *in,
                    size_t length, struct Out *o)
{
    unsigned long budget = Budget(length);
    int shouting = Shouting(in, length);
    size_t pos = 0, last = 0;
    struct TRMatch m;
    while (pos <= length)
    {
        const char *caps;
        size_t n, i;
        int plural, vowel = 0;
        if (!TRMatchAt(pattern, (const uint8_t *)in, length, pos, &m, &budget))
        {
            ++pos;
            continue;
        }
        Put(o, in + last, m.start - last);
        caps = in + m.group_start[1];
        n = m.group_end[1] - m.group_start[1];
        plural = m.group_end[2] > m.group_start[2];
        for (i = 0; i < n; ++i)
            if (strchr("AEIOU", caps[i]) != NULL)
                vowel = 1;
        if (InList(SayAsWords, sizeof(SayAsWords) / sizeof(SayAsWords[0]), caps, n))
        {
            /* As narrator-ts: the word, without any plural s. */
            if (n == 2 && caps[0] == 'O' && caps[1] == 'K')
                Puts(o, "okay");
            else
                Put(o, caps, n);
        }
        else if ((InList(CommonWords, sizeof(CommonWords) / sizeof(CommonWords[0]),
                         caps, n) && !plural) ||
                 (n == 1 && plural) || (shouting && vowel) || (n > 3 && vowel))
            Put(o, in + m.start, m.end - m.start);
        else
        {
            Puts(o, " ");
            Spell(o, caps, n);
            if (plural)
                Puts(o, "z");
            Puts(o, " ");
        }
        last = m.end;
        pos = m.end > m.start ? m.end : m.end + 1;
    }
    if (last < length)
        Put(o, in + last, length - last);
    return o->full ? -1 : 0;
}

static void Sentence(struct Out *o, const struct Text *t)
{
    (void)t;
    Puts(o, ". ");
}

/* The rest of clean(), after blank lines have become sentence ends:
   markers and anything unprintable become spaces (dashes a comma),
   whitespace collapses, a space before punctuation goes, and the ends are
   trimmed. Returns the length, or SIZE_MAX if out is too small. */
static size_t Clean(const char *in, size_t length, char *out, size_t size)
{
    size_t i, n = 0;
    int space = 1;
    for (i = 0; i < length; ++i)
    {
        uint8_t c = (uint8_t)in[i];
        const char *mapped;
        char one[2];
        if (c == TX_ENDASH || c == TX_EMDASH || c == TX_BAR)
            mapped = ", ";
        else if (c == TX_CELSIUS)
            mapped = " C";
        else if (c == TX_FAHRENHEIT)
            mapped = " F";
        else if (c >= ' ' && c <= '~' && c != '#')
        {
            one[0] = (char)c;
            one[1] = 0;
            mapped = one;
        }
        else
            mapped = " ";
        for (; *mapped != 0; ++mapped)
        {
            char d = *mapped;
            if (d == ' ')
            {
                space = 1;
                continue;
            }
            if (space && n > 0 && strchr(",.;:!?", d) == NULL)
            {
                if (n + 1 >= size)
                    return SIZE_MAX;
                out[n++] = ' ';
            }
            space = 0;
            if (n + 1 >= size)
                return SIZE_MAX;
            out[n++] = d;
        }
    }
    out[n] = 0;
    return n;
}

/* ------------------------------------------------------------ folding */

static const char *Fold(uint32_t cp)
{
    size_t lo = 0, hi = SCTextFoldCount;
    if (cp > 0xffff)
        return NULL;
    while (lo < hi)
    {
        size_t mid = (lo + hi) / 2;
        if (SCTextFolds[mid].codepoint == cp)
            return SCTextFoldStrings + SCTextFolds[mid].offset;
        if (SCTextFolds[mid].codepoint < cp)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

/* UTF-8 to the rules' bytes: see text_internal.h. */
static long FoldUtf8(const uint8_t *text, size_t length, struct Out *o,
                     size_t *error_offset)
{
    size_t i = 0;
    while (i < length)
    {
        uint8_t lead = text[i];
        size_t continuation, j;
        uint32_t cp;
        const char *folded;
        if (lead < 0x80)
        {
            Put(o, (const char *)&text[i], 1);
            ++i;
            continue;
        }
        if (lead >= 0xc2 && lead <= 0xdf)
        {
            continuation = 1;
            cp = lead & 0x1fU;
        }
        else if (lead >= 0xe0 && lead <= 0xef)
        {
            continuation = 2;
            cp = lead & 0x0fU;
        }
        else if (lead >= 0xf0 && lead <= 0xf4)
        {
            continuation = 3;
            cp = lead & 0x07U;
        }
        else
            goto malformed;
        if (i + continuation >= length)
            goto malformed;
        for (j = 1; j <= continuation; ++j)
        {
            if ((text[i + j] & 0xc0U) != 0x80U)
                goto malformed;
            cp = (cp << 6) | (text[i + j] & 0x3fU);
        }
        if ((continuation == 2 && cp < 0x800U) ||
                (continuation == 3 && cp < 0x10000U) ||
                (cp >= 0xd800U && cp <= 0xdfffU) || cp > 0x10ffffU)
            goto malformed;
        folded = Fold(cp);
        if (folded != NULL)
            Puts(o, folded);
        else
        {
            static const char other = (char)TX_OTHER;
            Put(o, &other, 1);
        }
        i += continuation + 1;
        continue;
malformed:
        if (error_offset != NULL)
            *error_offset = i;
        return SC_ERR_BAD_UTF8;
    }
    return o->full ? SC_ERR_NO_MEMORY : SC_OK;
}

/* ---------------------------------------------------------------- API */

size_t SCNormaliseSize(size_t length)
{
    /* The rules, and two working copies three times the input: enough for
       ordinary text. Text that is mostly digits needs more, and asks. */
    if (length > (SIZE_MAX - ARENA_SIZE - 1024) / 6)
        return 0;
    return length * 6 + ARENA_SIZE + 1024;
}

long SCNormaliseText(const uint8_t *text, size_t length, char *output,
                     size_t output_size, size_t *error_offset)
{
    uint8_t *arena = (uint8_t *)output, *arena_end;
    char *a, *b;
    size_t half, n, i;
    struct Out o;
    long rc;
    const struct TRNode *pattern;

    if (error_offset != NULL)
        *error_offset = 0;
    if ((text == NULL && length != 0) || output == NULL)
        return SC_ERR_BAD_PARAM;
    if (output_size < ARENA_SIZE + 64)
        return SC_ERR_NO_MEMORY;
    arena_end = arena + ARENA_SIZE;
    half = (output_size - ARENA_SIZE) / 2;
    a = (char *)arena_end;
    b = a + half;

    o.at = a;
    o.end = a + half;
    o.full = 0;
    rc = FoldUtf8(text, length, &o, error_offset);
    if (rc != SC_OK)
        return rc;
    n = (size_t)(o.at - a);

    for (i = 0; i < sizeof(Rules) / sizeof(Rules[0]); ++i)
    {
        char *swap;
        arena = (uint8_t *)output;
        pattern = TRCompile(Rules[i].pattern, &arena, arena_end);
        if (pattern == NULL)
            return SC_ERR_NO_MEMORY;
        o.at = b;
        o.end = b + half;
        o.full = 0;
        if (Apply(pattern, Rules[i].handler, a, n, &o) != 0)
            return SC_ERR_NO_MEMORY;
        n = (size_t)(o.at - b);
        swap = a;
        a = b;
        b = swap;
    }
    arena = (uint8_t *)output;
    pattern = TRCompile("\\b([A-Z]{1,5})(s?)\\b", &arena, arena_end);
    if (pattern == NULL)
        return SC_ERR_NO_MEMORY;
    o.at = b;
    o.end = b + half;
    o.full = 0;
    if (Acronyms(pattern, a, n, &o) != 0)
        return SC_ERR_NO_MEMORY;
    n = (size_t)(o.at - b);

    arena = (uint8_t *)output;
    pattern = TRCompile("\\s*\\n\\s*\\n\\s*", &arena, arena_end);
    if (pattern == NULL)
        return SC_ERR_NO_MEMORY;
    o.at = a;
    o.end = a + half;
    o.full = 0;
    if (Apply(pattern, Sentence, b, n, &o) != 0)
        return SC_ERR_NO_MEMORY;
    n = Clean(a, (size_t)(o.at - a), b, half);
    if (n == SIZE_MAX)
        return SC_ERR_NO_MEMORY;
    /* Last, the result goes to the front, over the compiled rules. */
    memmove(output, b, n + 1);
    return (long)n;
}
