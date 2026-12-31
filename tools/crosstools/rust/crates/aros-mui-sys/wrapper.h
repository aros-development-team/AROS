/* What bindgen makes bindings.rs from (see gen-bindings.sh): MUI and
 * Zune, the MUI custom classes the SDK has headers for, and the BOOPSI and
 * input definitions a class of one's own needs. */
#include <libraries/mui.h>
#include <clib/muimaster_protos.h>
#include <clib/intuition_protos.h>
#include <clib/alib_protos.h>
#include <clib/exec_protos.h>
#include <clib/graphics_protos.h>
#include <intuition/classusr.h>
#include <devices/inputevent.h>
#include <graphics/rastport.h>
#include <graphics/text.h>

/* Zune's own classes. Not zune/customclasses.h: C macros to write classes with. */
#include <zune/aboutwindow.h>
#include <zune/calendar.h>
#include <zune/clock.h>
#include <zune/flexgroup.h>
#include <zune/graph.h>
#include <zune/iconimage.h>
#include <zune/loginwindow.h>
#include <zune/prefseditor.h>
#include <zune/prefswindow.h>
#include <zune/systemprefswindow.h>

/* Third-party MUI classes shipped with AROS, where the build installed them. */
#if __has_include(<mui/Aboutbox_mcc.h>)
#include <mui/Aboutbox_mcc.h>
#endif
#if __has_include(<mui/BWin_mcc.h>)
#include <mui/BWin_mcc.h>
#endif
#if __has_include(<mui/BetterString_mcc.h>)
#include <mui/BetterString_mcc.h>
#endif
#if __has_include(<mui/Busy_mcc.h>)
#include <mui/Busy_mcc.h>
#endif
#if __has_include(<mui/Calltips_mcc.h>)
#include <mui/Calltips_mcc.h>
#endif
#if __has_include(<mui/HotkeyString_mcc.h>)
#include <mui/HotkeyString_mcc.h>
#endif
#if __has_include(<mui/Lamp_mcc.h>)
#include <mui/Lamp_mcc.h>
#endif
#if __has_include(<mui/Listtree_mcc.h>)
#include <mui/Listtree_mcc.h>
#endif
#if __has_include(<mui/Mailtext_mcc.h>)
#include <mui/Mailtext_mcc.h>
#endif
#if __has_include(<mui/NBalance_mcc.h>)
#include <mui/NBalance_mcc.h>
#endif
#if __has_include(<mui/NBitmap_mcc.h>)
#include <mui/NBitmap_mcc.h>
#endif
#if __has_include(<mui/NFloattext_mcc.h>)
#include <mui/NFloattext_mcc.h>
#endif
#if __has_include(<mui/NList_mcc.h>)
#include <mui/NList_mcc.h>
#endif
#if __has_include(<mui/NListtree_mcc.h>)
#include <mui/NListtree_mcc.h>
#endif
#if __has_include(<mui/NListview_mcc.h>)
#include <mui/NListview_mcc.h>
#endif
#if __has_include(<mui/NListviews_mcp.h>)
#include <mui/NListviews_mcp.h>
#endif
#if __has_include(<mui/Popplaceholder_mcc.h>)
#include <mui/Popplaceholder_mcc.h>
#endif
#if __has_include(<mui/Rawimage_mcc.h>)
#include <mui/Rawimage_mcc.h>
#endif
#if __has_include(<mui/TextEditor_mcc.h>)
#include <mui/TextEditor_mcc.h>
#endif
#if __has_include(<mui/TextEditor_mcp.h>)
#include <mui/TextEditor_mcp.h>
#endif
#if __has_include(<mui/TheBar_mcc.h>)
#include <mui/TheBar_mcc.h>
#endif
#if __has_include(<mui/Toolbar_mcc.h>)
#include <mui/Toolbar_mcc.h>
#endif
#if __has_include(<mui/Urltext_mcc.h>)
#include <mui/Urltext_mcc.h>
#endif
