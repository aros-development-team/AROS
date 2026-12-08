#ifndef HIDCTRL_LAYOUT_H
#define HIDCTRL_LAYOUT_H

/*
 *----------------------------------------------------------------------------
 *          Layouts of game controllers, read from DEVS:Controllers/USB
 *----------------------------------------------------------------------------
 *
 * This unit depends on nothing but the controller.hidd public header, so it
 * can be unit tested without Poseidon. hidcontroller.c reads the file and
 * feeds it one line at a time.
 */

#include <exec/types.h>
#include <hidd/controller.h>

#define HIDCTRL_LAYOUT_FILE     "DEVS:Controllers/USB"
#define HIDCTRL_LAYOUT_MAXLINE  2048
#define HIDCTRL_LAYOUT_MAXBIND  (vHidd_Controller_GP_ButtonCount + 2 * vHidd_Controller_GPA_AxisCount)
#define HIDCTRL_LAYOUT_NAMES    512

struct HidCtrlLayoutLabel
{
    UBYTE   hll_Button;     /* raw button index                     */
    UWORD   hll_Label;      /* vHidd_Controller_Label_*             */
    UWORD   hll_Name;       /* offset into hl_Names, 0 = no name    */
};

struct HidCtrlLayout
{
    struct Hidd_Controller_Binding hl_Bindings[HIDCTRL_LAYOUT_MAXBIND + 1];
    struct HidCtrlLayoutLabel      hl_Labels[HIDD_CONTROLLER_MAX_BUTTONS];
    UWORD                          hl_LabelCount;
    UWORD                          hl_NamesUsed;
    char                           hl_Names[HIDCTRL_LAYOUT_NAMES];
};

/* Result of looking at one line */
#define HIDCTRL_LINE_OTHER  0   /* comment, empty, or another device */
#define HIDCTRL_LINE_MATCH  1   /* this device: *out is filled in    */
#define HIDCTRL_LINE_BAD    2   /* this device, but not understood   */

ULONG hidctrl_ParseLayout(const char *line, UWORD vendor, UWORD product,
                          UWORD buttons, UWORD axes, UWORD hats, struct HidCtrlLayout *out);

#endif /* HIDCTRL_LAYOUT_H */
