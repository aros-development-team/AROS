/*
 *----------------------------------------------------------------------------
 *          Layouts of game controllers, read from DEVS:Controllers/USB
 *----------------------------------------------------------------------------
 *
 * One line per controller:
 *
 *   vendor:product,buttons/axes/hats,name,element:control,...,bN=label,...
 *
 * element is a standard element of hidd/controller.h without its prefix
 * (South, LeftShoulder, DpadUp, LeftX, RightTrigger ...), control is the raw
 * control that feeds it: bN, aN, +aN or -aN (the positive or negative half of
 * the axis), aN~ (inverted, also after a half) or hN.up, hN.right, hN.down,
 * hN.left. +element and -element feed one half of a standard axis. bN=label names the glyph printed on raw button N
 * (Cross, L1, Share ...), optionally followed by /text shown instead of the
 * glyph's own name. A line is used for a device with that vendor and product
 * number and exactly that number of buttons, axes and hats.
 */

#include "hidctrl_layout.h"

struct HidCtrlName
{
    const char *hn_Name;
    UWORD       hn_Value;
};

#define GP(n)   { #n, vHidd_Controller_Std_Button(vHidd_Controller_GP_##n) }
#define GPA(n)  { #n, vHidd_Controller_Std_Axis(vHidd_Controller_GPA_##n) }
#define LBL(n)  { #n, vHidd_Controller_Label_##n }

static const struct HidCtrlName hidctrl_Elements[] =
{
    GP(South), GP(East), GP(West), GP(North), GP(Back), GP(Guide), GP(Start),
    GP(LeftStick), GP(RightStick), GP(LeftShoulder), GP(RightShoulder),
    GP(DpadUp), GP(DpadDown), GP(DpadLeft), GP(DpadRight),
    GP(Misc1), GP(RightPaddle1), GP(LeftPaddle1), GP(RightPaddle2), GP(LeftPaddle2),
    GP(Touchpad), GP(Misc2), GP(Misc3), GP(Misc4), GP(Misc5), GP(Misc6),
    GPA(LeftX), GPA(LeftY), GPA(RightX), GPA(RightY), GPA(LeftTrigger), GPA(RightTrigger),
    { NULL, 0 }
};

static const struct HidCtrlName hidctrl_Labels[] =
{
    LBL(A), LBL(B), LBL(X), LBL(Y), LBL(Cross), LBL(Circle), LBL(Square), LBL(Triangle),
    LBL(Red), LBL(Blue), LBL(Green), LBL(Yellow), LBL(Play), LBL(Forward), LBL(Reverse),
    LBL(LB), LBL(RB), LBL(LT), LBL(RT), LBL(L1), LBL(R1), LBL(L2), LBL(R2), LBL(L3), LBL(R3),
    LBL(Start), LBL(Select), LBL(Back), LBL(Menu), LBL(View), LBL(Options),
    LBL(Share), LBL(Home), LBL(Guide), LBL(Plus), LBL(Minus), LBL(Capture),
    LBL(Paddle1), LBL(Paddle2), LBL(Paddle3), LBL(Paddle4),
    LBL(Fire), LBL(Thumb), LBL(Top), LBL(Pinkie), LBL(Trigger),
    LBL(DpadUp), LBL(DpadDown), LBL(DpadLeft), LBL(DpadRight),
    LBL(LeftStick), LBL(RightStick), LBL(Touchpad), LBL(Misc),
    { NULL, 0 }
};

static const struct HidCtrlName hidctrl_HatDirs[] =
{
    { "up", vHidd_Controller_Hat_Up }, { "right", vHidd_Controller_Hat_Right },
    { "down", vHidd_Controller_Hat_Down }, { "left", vHidd_Controller_Hat_Left },
    { NULL, 0 }
};

static char hl_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static BOOL hl_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* A field is the text up to the next ',' without the blanks around it */
static const char *hl_field(const char *s, const char **start, ULONG *len)
{
    const char *e;

    while (hl_space(*s)) s++;
    *start = s;
    for (e = s; *e && *e != ','; e++) ;
    s = *e ? e + 1 : e;
    while (e > *start && hl_space(e[-1])) e--;
    *len = e - *start;
    return s;
}

static BOOL hl_number(const char **s, const char *end, ULONG base, ULONG *value)
{
    const char *p = *s;
    ULONG v = 0, digits = 0;

    for (; p < end; p++, digits++)
    {
        char c = hl_lower(*p);
        ULONG d;

        if (c >= '0' && c <= '9') d = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else break;
        v = v * base + d;
        if (v > 0xFFFF) return FALSE;
    }
    if (!digits) return FALSE;
    *s = p;
    *value = v;
    return TRUE;
}

static BOOL hl_lookup(const struct HidCtrlName *table, const char *s, ULONG len, UWORD *value)
{
    for (; table->hn_Name; table++)
    {
        ULONG i;

        for (i = 0; i < len && table->hn_Name[i] && hl_lower(table->hn_Name[i]) == hl_lower(s[i]); i++) ;
        if (i == len && !table->hn_Name[i])
        {
            *value = table->hn_Value;
            return TRUE;
        }
    }
    return FALSE;
}

/* element:control */
static BOOL hl_binding(const char *s, ULONG len, const char *colon, UWORD buttons, UWORD axes, UWORD hats,
                       struct Hidd_Controller_Binding *b)
{
    const char *end = s + len, *p = colon + 1;
    UBYTE flags = vHidd_Controller_BF_Valid;
    ULONG n;
    UWORD out;

    if (*s == '+') { flags |= vHidd_Controller_BF_OutPos; s++; }
    else if (*s == '-') { flags |= vHidd_Controller_BF_OutNeg; s++; }
    if (!hl_lookup(hidctrl_Elements, s, colon - s, &out))
        return FALSE;

    b->hat_mask = 0;
    b->in_min = b->in_max = 0;
    b->out = out;
    b->reserved = 0;

    if (p < end && *p == '+') { flags |= vHidd_Controller_BF_HalfPos; p++; }
    else if (p < end && *p == '-') { flags |= vHidd_Controller_BF_HalfNeg; p++; }
    if (p >= end)
        return FALSE;

    switch (hl_lower(*p++))
    {
    case 'b':
        if (!hl_number(&p, end, 10, &n) || n >= buttons) return FALSE;
        b->in_kind = vHidd_Controller_Ctl_Button;
        break;
    case 'a':
        if (!hl_number(&p, end, 10, &n) || n >= axes) return FALSE;
        b->in_kind = vHidd_Controller_Ctl_Axis;
        if (p < end && *p == '~') { flags |= vHidd_Controller_BF_Invert; p++; }
        break;
    case 'h':
    {
        UWORD dir;

        if (!hl_number(&p, end, 10, &n) || n >= hats) return FALSE;
        if (p >= end || *p++ != '.' || !hl_lookup(hidctrl_HatDirs, p, end - p, &dir)) return FALSE;
        b->in_kind = vHidd_Controller_Ctl_Hat;
        b->hat_mask = (UBYTE)dir;
        p = end;
        break;
    }
    default:
        return FALSE;
    }
    if (p != end)
        return FALSE;
    if ((flags & (vHidd_Controller_BF_HalfPos | vHidd_Controller_BF_HalfNeg | vHidd_Controller_BF_Invert)) &&
        b->in_kind != vHidd_Controller_Ctl_Axis)
        return FALSE;
    if (b->in_kind == vHidd_Controller_Ctl_Axis)
    {
        /* controller.hidd goes by the input range; in_min > in_max inverts, 0/0 is the full range */
        WORD from = 0, to = 0;

        if (flags & vHidd_Controller_BF_HalfPos)      to = HIDD_CONTROLLER_AXIS_MAX;
        else if (flags & vHidd_Controller_BF_HalfNeg) to = HIDD_CONTROLLER_AXIS_MIN;
        else if (flags & vHidd_Controller_BF_Invert)  { from = HIDD_CONTROLLER_AXIS_MIN; to = HIDD_CONTROLLER_AXIS_MAX; }
        if (flags & vHidd_Controller_BF_Invert)       { b->in_min = to; b->in_max = from; }
        else                                          { b->in_min = from; b->in_max = to; }
    }
    b->in_index = (UBYTE)n;
    b->flags = flags;
    return TRUE;
}

/* bN=label or bN=label/text */
static BOOL hl_label(const char *s, ULONG len, const char *equals, UWORD buttons, struct HidCtrlLayout *out)
{
    const char *end = s + len, *p = s + 1, *slash;
    struct HidCtrlLayoutLabel *l;
    ULONG n;
    UWORD label;

    if (hl_lower(*s) != 'b' || !hl_number(&p, equals, 10, &n) || p != equals || n >= buttons)
        return FALSE;
    for (slash = equals + 1; slash < end && *slash != '/'; slash++) ;
    if (!hl_lookup(hidctrl_Labels, equals + 1, slash - (equals + 1), &label))
        return FALSE;
    if (out->hl_LabelCount >= HIDD_CONTROLLER_MAX_BUTTONS)
        return FALSE;

    l = &out->hl_Labels[out->hl_LabelCount++];
    l->hll_Button = (UBYTE)n;
    l->hll_Label = label;
    l->hll_Name = 0;
    if (slash < end)
    {
        ULONG textlen = end - (slash + 1);

        if (!textlen || out->hl_NamesUsed + textlen + 1 > HIDCTRL_LAYOUT_NAMES)
            return FALSE;
        l->hll_Name = out->hl_NamesUsed;
        while (++slash < end)
            out->hl_Names[out->hl_NamesUsed++] = *slash;
        out->hl_Names[out->hl_NamesUsed++] = 0;
    }
    return TRUE;
}

ULONG hidctrl_ParseLayout(const char *line, UWORD vendor, UWORD product,
                          UWORD buttons, UWORD axes, UWORD hats, struct HidCtrlLayout *out)
{
    const char *f, *p, *end;
    ULONG len, v, pr, nb, na, nh, count = 0;

    line = hl_field(line, &f, &len);
    if (!len || *f == ';' || *f == '#')
        return HIDCTRL_LINE_OTHER;

    /* vendor:product */
    p = f; end = f + len;
    if (!hl_number(&p, end, 16, &v) || p >= end || *p++ != ':' || !hl_number(&p, end, 16, &pr) || p != end)
        return HIDCTRL_LINE_OTHER;
    if (v != vendor || pr != product)
        return HIDCTRL_LINE_OTHER;

    /* buttons/axes/hats */
    line = hl_field(line, &f, &len);
    p = f; end = f + len;
    if (!hl_number(&p, end, 10, &nb) || p >= end || *p++ != '/' ||
        !hl_number(&p, end, 10, &na) || p >= end || *p++ != '/' ||
        !hl_number(&p, end, 10, &nh) || p != end)
        return HIDCTRL_LINE_BAD;
    if (nb != buttons || na != axes || nh != hats)
        return HIDCTRL_LINE_OTHER;

    /* name: informational */
    line = hl_field(line, &f, &len);

    out->hl_LabelCount = 0;
    out->hl_NamesUsed = 1;      /* offset 0 means "no name" */
    out->hl_Names[0] = 0;

    while (*line)
    {
        const char *sep;

        line = hl_field(line, &f, &len);
        if (!len)
            continue;
        for (sep = f; sep < f + len && *sep != ':' && *sep != '='; sep++) ;
        if (sep == f + len)
            return HIDCTRL_LINE_BAD;
        if (*sep == ':')
        {
            if (count >= HIDCTRL_LAYOUT_MAXBIND ||
                !hl_binding(f, len, sep, buttons, axes, hats, &out->hl_Bindings[count]))
                return HIDCTRL_LINE_BAD;
            count++;
        }
        else if (!hl_label(f, len, sep, buttons, out))
            return HIDCTRL_LINE_BAD;
    }
    if (!count)
        return HIDCTRL_LINE_BAD;

    out->hl_Bindings[count].in_kind = 0;
    out->hl_Bindings[count].in_index = 0;
    out->hl_Bindings[count].hat_mask = 0;
    out->hl_Bindings[count].flags = 0;
    out->hl_Bindings[count].in_min = out->hl_Bindings[count].in_max = 0;
    out->hl_Bindings[count].out = vHidd_Controller_Std_None;
    out->hl_Bindings[count].reserved = 0;
    return HIDCTRL_LINE_MATCH;
}
