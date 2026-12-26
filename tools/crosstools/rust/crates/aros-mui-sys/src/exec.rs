use core::ffi::c_void;
use crate::ULONG;

// Exec is called through SysBase's jump table. libexec's stubs live in one
// object that also defines `open` and `close`, which would replace posixc's
// and break all file I/O. So keep Wait out of bindgen's allowlist.
unsafe extern "C" {
    static SysBase: *mut c_void;
}

unsafe fn lvo(n: isize) -> *const c_void {
    unsafe { *SysBase.cast::<*const c_void>().offset(-n) }
}

pub unsafe fn Wait(signals: ULONG) -> ULONG {
    unsafe {
        let f: unsafe extern "C" fn(ULONG, *mut c_void) -> ULONG = core::mem::transmute(lvo(53));
        f(signals, SysBase)
    }
}
