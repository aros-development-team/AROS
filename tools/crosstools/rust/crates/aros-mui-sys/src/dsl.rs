use core::ffi::CStr;
use crate::*;

// Class names without the MUIC_ prefix, so obj!(Window { ... }) finds
// MUIC_Window: every class in the bindings (see gen-bindings.sh).
pub mod class {
    use crate::*;
    include!(concat!(env!("AROS_MUI_SYS_GENDIR"), "/classes.rs"));
}

// The short names from the C macros in libraries/mui.h.
pub const Child: Tag = MUIA_Group_Child;
pub const SubWindow: Tag = MUIA_Application_Window;
pub const WindowContents: Tag = MUIA_Window_RootObject;

/// An object's sizes as MUI worked them out, like C's _minwidth() and
/// friends. Valid from MUIM_AskMinMax on, as in a layout hook.
pub unsafe fn min_max(obj: *mut Object) -> MUI_MinMax {
    unsafe { (*(obj as *const __dummyAreaData__)).mad.mad_MinMax }
}

pub unsafe fn simple_button(label: &CStr) -> *mut Object {
    MUI_MakeObjectA(MUIO_Button as LONG, [label.as_ptr() as IPTR].as_mut_ptr())
}

/// C's HSpace(x): a gap `pixels` wide; 0 takes the room left.
pub unsafe fn hspace(pixels: u32) -> *mut Object {
    MUI_MakeObjectA(MUIO_HSpace as LONG, [pixels as IPTR].as_mut_ptr())
}

/// C's VSpace(x): a gap `pixels` high; 0 takes the room left.
pub unsafe fn vspace(pixels: u32) -> *mut Object {
    MUI_MakeObjectA(MUIO_VSpace as LONG, [pixels as IPTR].as_mut_ptr())
}
