/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: hidlayout_test - unit test for the hid.class controller layout
          parser (rom/usb/classes/hid/hidctrl_layout.c), which is compiled in.
          Runs without Poseidon or any USB device.

    Usage: hidlayout_test [SERIAL]
*/

#include <exec/types.h>
#include <dos/dos.h>
#include <exec/rawfmt.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <aros/debug.h>
#include <string.h>

#include "hidctrl_layout.c"

const char version[] = "$VER: hidlayout_test 1.0 (7.12.2026)";

static BOOL g_serial = FALSE;
static ULONG g_checks = 0, g_failures = 0;

static void sim_vout(CONST_STRPTR fmt, RAWARG args)
{
    VPrintf(fmt, args);
    if (g_serial)
    {
        char buf[512];
        RawDoFmt(fmt, args, RAWFMTFUNC_STRING, buf);
        kprintf("%s", buf);
    }
}
static void sim_out(CONST_STRPTR fmt, ...)
{
    AROS_SLOWSTACKFORMAT_PRE(fmt);
    sim_vout(fmt, AROS_SLOWSTACKFORMAT_ARG(fmt));
    AROS_SLOWSTACKFORMAT_POST(fmt);
}
#undef Printf
#define Printf sim_out

static void check(const char *what, LONG got, LONG expected)
{
    g_checks++;
    if (got != expected)
    {
        g_failures++;
        Printf("FAIL %s: expected %ld, got %ld\n", what, expected, got);
    }
}

static struct HidCtrlLayout g_layout;

#define PARSE(line) hidctrl_ParseLayout(line, 0x054C, 0x0CE6, 15, 6, 1, &g_layout)

/* The line the class installs for the DualSense on USB */
static const char dualsense_line[] =
    "054C:0CE6,15/6/1,DualSense Wireless Controller,West:b0,South:b1,East:b2,North:b3,"
    "LeftShoulder:b4,RightShoulder:b5,Back:b8,Start:b9,LeftStick:b10,RightStick:b11,Guide:b12,"
    "Touchpad:b13,Misc1:b14,DpadUp:h0.up,DpadDown:h0.down,DpadLeft:h0.left,DpadRight:h0.right,"
    "LeftX:a0,LeftY:a1,RightX:a2,RightY:a3,LeftTrigger:a4,RightTrigger:a5,"
    "b0=Square,b1=Cross,b2=Circle,b3=Triangle,b4=L1,b5=R1,b6=L2,b7=R2,b8=Share/Create,b9=Options,"
    "b10=L3,b11=R3,b12=Home/PS,b13=Touchpad,b14=Misc/Mute\n";

#define B_BTN(raw, std)  { vHidd_Controller_Ctl_Button, raw, 0, vHidd_Controller_BF_Valid, 0, 0, \
                           vHidd_Controller_Std_Button(vHidd_Controller_GP_##std), 0 }
#define B_AXIS(raw, std) { vHidd_Controller_Ctl_Axis, raw, 0, vHidd_Controller_BF_Valid, 0, 0, \
                           vHidd_Controller_Std_Axis(vHidd_Controller_GPA_##std), 0 }
#define B_HAT(dir, std)  { vHidd_Controller_Ctl_Hat, 0, vHidd_Controller_Hat_##dir, vHidd_Controller_BF_Valid, 0, 0, \
                           vHidd_Controller_Std_Button(vHidd_Controller_GP_##std), 0 }

static const struct Hidd_Controller_Binding dualsense_want[] =
{
    B_BTN(0, West), B_BTN(1, South), B_BTN(2, East), B_BTN(3, North),
    B_BTN(4, LeftShoulder), B_BTN(5, RightShoulder),
    B_BTN(8, Back), B_BTN(9, Start), B_BTN(10, LeftStick), B_BTN(11, RightStick),
    B_BTN(12, Guide), B_BTN(13, Touchpad), B_BTN(14, Misc1),
    B_HAT(Up, DpadUp), B_HAT(Down, DpadDown), B_HAT(Left, DpadLeft), B_HAT(Right, DpadRight),
    B_AXIS(0, LeftX), B_AXIS(1, LeftY), B_AXIS(2, RightX), B_AXIS(3, RightY),
    B_AXIS(4, LeftTrigger), B_AXIS(5, RightTrigger),
    { 0, 0, 0, 0, 0, 0, vHidd_Controller_Std_None, 0 }
};

static const struct { UBYTE button; UWORD label; const char *name; } dualsense_labels[] =
{
    {  0, vHidd_Controller_Label_Square, NULL }, {  1, vHidd_Controller_Label_Cross, NULL },
    {  2, vHidd_Controller_Label_Circle, NULL }, {  3, vHidd_Controller_Label_Triangle, NULL },
    {  4, vHidd_Controller_Label_L1, NULL },     {  5, vHidd_Controller_Label_R1, NULL },
    {  6, vHidd_Controller_Label_L2, NULL },     {  7, vHidd_Controller_Label_R2, NULL },
    {  8, vHidd_Controller_Label_Share, "Create" }, {  9, vHidd_Controller_Label_Options, NULL },
    { 10, vHidd_Controller_Label_L3, NULL },     { 11, vHidd_Controller_Label_R3, NULL },
    { 12, vHidd_Controller_Label_Home, "PS" },   { 13, vHidd_Controller_Label_Touchpad, NULL },
    { 14, vHidd_Controller_Label_Misc, "Mute" }
};

static void test_dualsense(void)
{
    ULONG i;

    check("dualsense line", PARSE(dualsense_line), HIDCTRL_LINE_MATCH);
    for (i = 0; i < sizeof(dualsense_want) / sizeof(dualsense_want[0]); i++)
    {
        const struct Hidd_Controller_Binding *w = &dualsense_want[i], *g = &g_layout.hl_Bindings[i];

        check("dualsense binding kind", g->in_kind, w->in_kind);
        check("dualsense binding index", g->in_index, w->in_index);
        check("dualsense binding hat", g->hat_mask, w->hat_mask);
        check("dualsense binding flags", g->flags, w->flags);
        check("dualsense binding min", g->in_min, w->in_min);
        check("dualsense binding max", g->in_max, w->in_max);
        check("dualsense binding out", g->out, w->out);
    }
    check("dualsense labels", g_layout.hl_LabelCount, 15);
    for (i = 0; i < 15 && i < g_layout.hl_LabelCount; i++)
    {
        const struct HidCtrlLayoutLabel *l = &g_layout.hl_Labels[i];
        const char *name = l->hll_Name ? &g_layout.hl_Names[l->hll_Name] : NULL;

        check("dualsense label button", l->hll_Button, dualsense_labels[i].button);
        check("dualsense label", l->hll_Label, dualsense_labels[i].label);
        check("dualsense label has name", name != NULL, dualsense_labels[i].name != NULL);
        if (name && dualsense_labels[i].name)
            check("dualsense label name", strcmp(name, dualsense_labels[i].name), 0);
    }
}

static void test_matching(void)
{
    check("other product", PARSE("054C:0CE7,15/6/1,x,South:b0"), HIDCTRL_LINE_OTHER);
    check("other vendor", PARSE("054D:0CE6,15/6/1,x,South:b0"), HIDCTRL_LINE_OTHER);
    check("other button count", PARSE("054C:0CE6,14/6/1,x,South:b0"), HIDCTRL_LINE_OTHER);
    check("other axis count", PARSE("054C:0CE6,15/5/1,x,South:b0"), HIDCTRL_LINE_OTHER);
    check("other hat count", PARSE("054C:0CE6,15/6/0,x,South:b0"), HIDCTRL_LINE_OTHER);
    check("comment", PARSE("; 054C:0CE6,15/6/1,x,South:b0"), HIDCTRL_LINE_OTHER);
    check("empty line", PARSE("\n"), HIDCTRL_LINE_OTHER);
    check("blanks and case", PARSE(" 054c:0ce6 , 15/6/1 , x , south:B0 , B0=cross \r\n"), HIDCTRL_LINE_MATCH);
}

static void test_bad(void)
{
    check("no counts", PARSE("054C:0CE6,x,South:b0"), HIDCTRL_LINE_BAD);
    check("unknown element", PARSE("054C:0CE6,15/6/1,x,Sideways:b0"), HIDCTRL_LINE_BAD);
    check("button beyond the device", PARSE("054C:0CE6,15/6/1,x,South:b15"), HIDCTRL_LINE_BAD);
    check("axis beyond the device", PARSE("054C:0CE6,15/6/1,x,LeftX:a6"), HIDCTRL_LINE_BAD);
    check("hat beyond the device", PARSE("054C:0CE6,15/6/1,x,DpadUp:h1.up"), HIDCTRL_LINE_BAD);
    check("unknown hat direction", PARSE("054C:0CE6,15/6/1,x,DpadUp:h0.north"), HIDCTRL_LINE_BAD);
    check("unknown label", PARSE("054C:0CE6,15/6/1,x,South:b0,b0=Sparkle"), HIDCTRL_LINE_BAD);
    check("label beyond the device", PARSE("054C:0CE6,15/6/1,x,South:b0,b15=Cross"), HIDCTRL_LINE_BAD);
    check("empty label text", PARSE("054C:0CE6,15/6/1,x,South:b0,b0=Cross/"), HIDCTRL_LINE_BAD);
    check("no bindings", PARSE("054C:0CE6,15/6/1,x"), HIDCTRL_LINE_BAD);
    check("text after a control", PARSE("054C:0CE6,15/6/1,x,South:b0x"), HIDCTRL_LINE_BAD);
    check("half of a button", PARSE("054C:0CE6,15/6/1,x,South:+b0"), HIDCTRL_LINE_BAD);
    check("field without : or =", PARSE("054C:0CE6,15/6/1,x,South:b0,East"), HIDCTRL_LINE_BAD);
}

/* The input range is what controller.hidd evaluates: in_min > in_max inverts, 0/0 is the full range */
static void test_ranges(void)
{
    const struct Hidd_Controller_Binding *b = g_layout.hl_Bindings;

    check("range line", PARSE("054C:0CE6,15/6/1,x,LeftX:a0,LeftTrigger:+a1,RightTrigger:-a2,RightX:a3~,"
                              "LeftY:+a4~,RightY:-a5~,+LeftX:b3,-LeftX:b4"), HIDCTRL_LINE_MATCH);

    check("aN min", b[0].in_min, 0);                            check("aN max", b[0].in_max, 0);
    check("aN flags", b[0].flags, vHidd_Controller_BF_Valid);

    check("+aN min", b[1].in_min, 0);                           check("+aN max", b[1].in_max, HIDD_CONTROLLER_AXIS_MAX);
    check("+aN flags", b[1].flags, vHidd_Controller_BF_Valid | vHidd_Controller_BF_HalfPos);

    check("-aN min", b[2].in_min, 0);                           check("-aN max", b[2].in_max, HIDD_CONTROLLER_AXIS_MIN);
    check("-aN flags", b[2].flags, vHidd_Controller_BF_Valid | vHidd_Controller_BF_HalfNeg);

    check("aN~ min", b[3].in_min, HIDD_CONTROLLER_AXIS_MAX);    check("aN~ max", b[3].in_max, HIDD_CONTROLLER_AXIS_MIN);
    check("aN~ flags", b[3].flags, vHidd_Controller_BF_Valid | vHidd_Controller_BF_Invert);

    check("+aN~ min", b[4].in_min, HIDD_CONTROLLER_AXIS_MAX);   check("+aN~ max", b[4].in_max, 0);
    check("-aN~ min", b[5].in_min, HIDD_CONTROLLER_AXIS_MIN);   check("-aN~ max", b[5].in_max, 0);

    check("+element flags", b[6].flags, vHidd_Controller_BF_Valid | vHidd_Controller_BF_OutPos);
    check("+element kind", b[6].in_kind, vHidd_Controller_Ctl_Button);
    check("-element flags", b[7].flags, vHidd_Controller_BF_Valid | vHidd_Controller_BF_OutNeg);
    check("end of table", b[8].out, vHidd_Controller_Std_None);
}

/* A line cut off in the middle of a field must not come out as a shorter, valid one */
static void test_truncated(void)
{
    check("cut in a label name", PARSE("054C:0CE6,15/6/1,x,South:b0,b8=Sha"), HIDCTRL_LINE_BAD);
    check("cut in an element", PARSE("054C:0CE6,15/6/1,x,South:b0,Eas"), HIDCTRL_LINE_BAD);
    check("cut after a separator", PARSE("054C:0CE6,15/6/1,x,South:b0,East:"), HIDCTRL_LINE_BAD);
}

int main(void)
{
    IPTR args[1] = { 0 };
    struct RDArgs *rda = ReadArgs("SERIAL/S", args, NULL);

    g_serial = args[0] ? TRUE : FALSE;

    test_dualsense();
    test_matching();
    test_bad();
    test_ranges();
    test_truncated();

    Printf("hidlayout_test: %lu check(s), %lu failure(s)\n", g_checks, g_failures);
    if (rda)
        FreeArgs(rda);
    return g_failures ? RETURN_ERROR : RETURN_OK;
}
