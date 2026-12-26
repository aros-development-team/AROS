# Guigfx.mcc API

Class name `MUIC_Guigfx` ("Guigfx.mcc"), superclass Area. Version 20. Header `include/mui/Guigfx_mcc.h`. I: at creation, S: with set(), G: with get().

An object needs a picture: creating one without `Picture`, `FileName`, `BitmapInfo` or `ImageInfo` that gives a picture fails (NULL), as with Guigfx.mcc 19.

## Attributes

| Attribute | Value | Use | Meaning |
|---|---|---|---|
| `MUIA_Guigfx_Picture` | 0xfec20000 | ISG, APTR | A guigfx.library picture. Set: its pixels are read once (guigfx.library 15 or later must be installed); the picture stays the program's. Get: the picture that was set; for a picture from a file, bitmap or image, a guigfx.library picture made from it when guigfx.library is installed (owned by the object), else NULL. |
| `MUIA_Guigfx_FileName` | 0xfec20001 | IS, STRPTR | A picture file in any format the system's datatypes read. When it cannot be read, the shown picture stays. |
| `MUIA_Guigfx_BitmapInfo` | 0xfec20002 | IS, struct MUIP_Guigfx_BitMapInfo * | A bitmap. Up to 8 planes: pens coloured with `ColorTable`; deeper: its own colours. `Mask` (optional) is a mask plane, used with `NITRF_MASK`. `AspectX`, `AspectY` (optional) give the pixel aspect. The bitmap is copied. |
| `MUIA_Guigfx_ImageInfo` | 0xfec20003 | IS, struct MUIP_Guigfx_ImageInfo * | An Intuition image of up to 8 planes, read as `DrawImage()` does (`PlanePick`, `PlaneOnOff`), coloured with `ColorTable`. Copied. |
| `MUIA_Guigfx_Transparency` | 0xfec20004 | ISG, ULONG | 0: opaque. `NITRF_MASK`: the picture's alpha or mask. `NITRF_RGB`: the colour `TransparentColor`. With both, the mask wins when the picture has one. Default 0. |
| `MUIA_Guigfx_TransparentColor` | 0xfec20005 | ISG, ULONG | 0x00RRGGBB, for `NITRF_RGB`. Default 0. |
| `MUIA_Guigfx_Quality` | 0xfec20006 | ISG, ULONG | `MUIV_Guigfx_Quality_Low` (0, default): the nearest pixel. `Medium`, `High`, `Best` (1-3): averaged when shrinking, blended when enlarging. |
| `MUIA_Guigfx_ScaleMode` | 0xfec20007 | ISG, ULONG | `NISMF_SCALEUP`, `NISMF_SCALEDOWN`, `NISMF_KEEPASPECT_PICTURE`, `NISMF_KEEPASPECT_SCREEN` (and `NISMF_SCALEFREE`, `NISMF_KEEPASPECT`). Default 0: the natural size. |
| `MUIA_Guigfx_ShowRect` | 0xfec20008 | ISG, struct Rect32 * | The part of the picture shown; `MaxX` and `MaxY` are exclusive. Limited to the picture; an empty one shows all. A new picture shows all again. Get: a pointer to the object's struct Rect32. |
| `MUIA_Version`, `MUIA_Revision` | | G | 20, 0. |

`ColorTable` is a table of RGB32 triplets (three ULONGs per pen; the top byte of each is used) or one of `MUIV_Guigfx_WBPalette` (-1, the Workbench screen's colours), `MUIV_Guigfx_GreyPalette` (-3, pen i grey 255 * i / pens, as in Guigfx.mcc 19), `MUIV_Guigfx_CurrentPalette` (-5, the colours of the object's screen once it is set up, the Workbench's before).

## Size and placement

The natural size is the size of the part shown, corrected for the screen's pixel shape with `NISMF_KEEPASPECT_SCREEN` (from the picture's and the display mode's aspect). The object asks for: default the natural size; minimum 2 x 2 with `NISMF_SCALEDOWN`, else the natural size; maximum unlimited with `NISMF_SCALEUP`, else the natural size. `MUIA_FixWidth` and `MUIA_FixHeight` override these as for any Area.

Drawing: without scaling bits the picture is drawn at its natural size in the top left corner. With a `KEEPASPECT` bit it is as large as fits with its proportions, centred, and the object's background fills the rest. Otherwise it fills the object. A new picture or show rectangle on an object in a window lays the window out again.

## Notifications

Attributes set with set() notify as for any object. A picture set through `FileName`, `BitmapInfo` or `ImageInfo` sends no notification of `MUIA_Guigfx_Picture` (Guigfx.mcc 19 sent one with its guigfx.library picture).

## Memory

The object keeps the picture's pixels (4 bytes a pixel), and while it is shown one more copy at the source size and one at the drawn size. Hiding the object frees the two copies.

## Differences from Guigfx.mcc 19

- Scaling and transparency are drawn by the class (no guigfx.library): no dithering on screens of up to 256 colours; alpha is blended, not a 1-bit mask.
- `ShowRect` sizes the object by the part shown and reads back as the struct Rect32 that was set.
- A picture that cannot be loaded leaves the shown one in place.
- ILBM masks (masking 1) are not shown, as with the original: AROS' ilbm.datatype does not pass the mask plane on.

## Building and testing

Build the class with make workbench-classes-zune-guigfx and the test with make test-zune. Run Guigfx from the Zune tests drawer on a truecolour screen with the test window unobscured. The test creates its own pictures. It requires neither guigfx.library nor external image files.

The resampler accepts source dimensions up to 32767 per axis. The ARGB row stride for CyberGraphX calls limits bitmap input and rendered output to 16383 pixels in width.
