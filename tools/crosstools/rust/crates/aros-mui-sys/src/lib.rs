#![cfg(target_os = "aros")]
#![allow(non_upper_case_globals, non_camel_case_types, non_snake_case, dead_code)]

include!(concat!(env!("AROS_MUI_SYS_GENDIR"), "/bindings.rs"));

mod macros;
pub use macros::TagValue;

mod dsl;
pub use dsl::*;

mod exec;
pub use exec::Wait;

mod custom;
pub use custom::*;

const _: () = assert!(core::mem::size_of::<TagItem>() == 2 * core::mem::size_of::<usize>());

// Layout hooks write into these; the offsets are what the target compiler
// gives for the STACKED fields on 64-bit targets.
#[cfg(target_pointer_width = "64")]
const _: () = {
    use core::mem::{offset_of, size_of};
    assert!(size_of::<MUI_LayoutMsg>() == 64);
    assert!(offset_of!(MUI_LayoutMsg, lm_MinMax) == 16);
    assert!(offset_of!(MUI_LayoutMsg, lm_Layout) == 32);
    assert!(offset_of!(__dummyAreaData__, mad) == 64);
    assert!(offset_of!(MUI_AreaData, mad_MinMax) == 24);
    assert!(offset_of!(opSet, ops_AttrList) == 8 && size_of::<opSet>() == 24);
    assert!(offset_of!(opGet, opg_AttrID) == 8 && offset_of!(opGet, opg_Storage) == 16);
};
