// Copyright (C) 2026, The AROS Development Team. All rights reserved.

//! Zune classes written in Rust. A type implementing `MuiClass` becomes a
//! subclass of its `SUPER` class, which is Area or a subclass of it: every
//! object owns a value of the type, made in OM_NEW and dropped in OM_DISPOSE.
//! The dispatcher calls the superclass where MUI expects it, so the trait's
//! methods only add to what the superclass does.

use core::cell::Cell;
use core::ffi::CStr;
use core::marker::PhantomData;
use core::{mem, ptr};

use crate::*;

/// A class's behaviour. Each method runs after the superclass has done its
/// part, except where noted; what a method does not handle stays with the
/// superclass.
///
/// `self` is borrowed for the length of one method. Calling methods of the
/// same object from inside one (MUI_Redraw, SetAttrs on itself) would run
/// another method on it meanwhile, so use `Area::redraw`, which waits until
/// the method has returned.
#[allow(unused_variables)]
pub trait MuiClass: Sized + 'static {
    /// The class this one extends: `MUIC_Area` or a subclass of it, such as
    /// `MUIC_Text`. `CustomClass::create` refuses any other.
    const SUPER: &'static [u8];

    /// OM_NEW: the object's value, from the tags it is created with. `None`
    /// makes the creation fail.
    fn new(area: &Area, tags: Tags) -> Option<Self>;

    /// OM_SET, before the superclass: one attribute being set.
    fn set(&mut self, area: &Area, tag: Tag, value: IPTR) {}

    /// OM_GET: the value of one of this class's attributes, or `None` for the
    /// superclass to answer.
    fn get(&self, area: &Area, tag: Tag) -> Option<IPTR> {
        None
    }

    /// MUIM_Setup: the object is about to be shown in a window; pens, fonts
    /// and event handlers are taken here. `false` makes it fail; `cleanup`
    /// runs then too.
    fn setup(&mut self, area: &Area) -> bool {
        true
    }

    /// MUIM_Cleanup, before the superclass: give back what `setup` took.
    fn cleanup(&mut self, area: &Area) {}

    /// MUIM_AskMinMax: add the room the contents need to `minmax`, which
    /// holds the frame and spacing already.
    fn ask_min_max(&mut self, area: &Area, minmax: &mut MUI_MinMax) {}

    /// MUIM_Show: the object has a place in the window.
    fn show(&mut self, area: &Area) {}

    /// MUIM_Hide, before the superclass.
    fn hide(&mut self, area: &Area) {}

    /// MUIM_Draw: draw the contents; the superclass has drawn the frame and
    /// background. `flags` holds MADF_DRAWOBJECT or MADF_DRAWUPDATE.
    fn draw(&mut self, area: &Area, flags: ULONG) {}

    /// MUIM_HandleEvent for an `EventHandler` this object added, unless the
    /// object is disabled. Returns
    /// MUI_EventHandlerRC_Eat to keep the event from other handlers.
    fn handle_event(&mut self, area: &Area, imsg: Option<&IntuiMessage>, muikey: LONG) -> ULONG {
        0
    }

    /// Any other method, or `None` to leave it to the superclass.
    fn method(&mut self, area: &Area, msg: Msg) -> Option<IPTR> {
        None
    }
}

/// A class made from `T`. Objects of it are made with `new_object`; the
/// class must outlive them, so drop it only once the application is disposed.
pub struct CustomClass<T: MuiClass> {
    mcc: *mut MUI_CustomClass,
    _type: PhantomData<T>,
}

impl<T: MuiClass> CustomClass<T> {
    /// `None` if the class cannot be made or `T::SUPER` is not an Area class.
    pub unsafe fn create() -> Option<CustomClass<T>> {
        unsafe {
            let dispatcher = dispatch::<T> as unsafe extern "C" fn(*mut IClass, *mut Object, Msg) -> IPTR;
            let mcc = MUI_CreateCustomClass(
                ptr::null_mut(),
                T::SUPER.as_ptr(),
                ptr::null_mut(),
                mem::size_of::<*mut T>() as ULONG,
                dispatcher as APTR,
            );
            if mcc.is_null() {
                return None;
            }
            let class = CustomClass { mcc, _type: PhantomData };
            // `Area` reads the object's Area data.
            if !is_area((*mcc).mcc_Super) {
                return None;
            }
            // Class dispatchers get their arguments in registers on m68k;
            // HookEntry calls h_SubEntry as a C function.
            let hook = &mut (*(*mcc).mcc_Class).cl_Dispatcher;
            hook.h_Entry = HookEntry as APTR;
            hook.h_SubEntry = dispatcher as APTR;
            Some(class)
        }
    }

    pub fn class(&self) -> *mut IClass {
        unsafe { (*self.mcc).mcc_Class }
    }

    /// intuition's NewObjectA on this class.
    pub unsafe fn new_object(&self, tags: *mut TagItem) -> *mut Object {
        unsafe { NewObjectA(self.class(), ptr::null_mut(), tags).cast() }
    }
}

impl<T: MuiClass> Drop for CustomClass<T> {
    fn drop(&mut self) {
        unsafe { MUI_DeleteCustomClass(self.mcc) };
    }
}

/// Whether `cl` is MUIC_Area or a subclass of it.
unsafe fn is_area(mut cl: *mut IClass) -> bool {
    unsafe {
        while !cl.is_null() {
            let id = (*cl).cl_ID;
            if !id.is_null() && CStr::from_ptr(id.cast()).to_bytes_with_nul() == MUIC_Area {
                return true;
            }
            cl = (*cl).cl_Super;
        }
        false
    }
}

/// The instance data: the object's value, boxed. Instance memory comes
/// cleared, so it reads null until OM_NEW has set it.
unsafe fn instance<T>(cl: *mut IClass, obj: *mut Object) -> *mut *mut T {
    unsafe { obj.cast::<u8>().add((*cl).cl_InstOffset as usize).cast() }
}

unsafe extern "C" fn dispatch<T: MuiClass>(cl: *mut IClass, obj: *mut Object, msg: Msg) -> IPTR {
    unsafe {
        let id = (*msg).MethodID;
        if id == OM_NEW {
            let obj = DoSuperMethodA(cl, obj, msg) as *mut Object;
            if obj.is_null() {
                return 0;
            }
            let area = Area::new(cl, obj);
            return match T::new(&area, Tags((*msg.cast::<opSet>()).ops_AttrList)) {
                Some(value) => {
                    instance::<T>(cl, obj).write_unaligned(Box::into_raw(Box::new(value)));
                    obj as IPTR
                }
                None => {
                    CoerceMethodA(cl, obj, method![OM_DISPOSE].as_mut_ptr() as Msg);
                    0
                }
            };
        }

        let slot = instance::<T>(cl, obj);
        let this = slot.read_unaligned();
        if this.is_null() {
            return DoSuperMethodA(cl, obj, msg);
        }
        if id == OM_DISPOSE {
            slot.write_unaligned(ptr::null_mut());
            drop(Box::from_raw(this));
            return DoSuperMethodA(cl, obj, msg);
        }

        let area = Area::new(cl, obj);
        let result = match id {
            OM_SET => {
                for (tag, value) in Tags((*msg.cast::<opSet>()).ops_AttrList) {
                    (*this).set(&area, tag, value);
                }
                DoSuperMethodA(cl, obj, msg)
            }
            OM_GET => {
                let get = &*msg.cast::<opGet>();
                match (*this).get(&area, get.opg_AttrID) {
                    Some(value) => {
                        *get.opg_Storage = value;
                        1
                    }
                    None => DoSuperMethodA(cl, obj, msg),
                }
            }
            MUIM_Setup => {
                if DoSuperMethodA(cl, obj, msg) == 0 {
                    return 0;
                }
                if !(*this).setup(&area) {
                    (*this).cleanup(&area);
                    DoSuperMethodA(cl, obj, method![MUIM_Cleanup].as_mut_ptr() as Msg);
                    return 0;
                }
                1
            }
            MUIM_Cleanup => {
                (*this).cleanup(&area);
                DoSuperMethodA(cl, obj, msg)
            }
            MUIM_AskMinMax => {
                let result = DoSuperMethodA(cl, obj, msg);
                (*this).ask_min_max(&area, &mut *(*msg.cast::<MUIP_AskMinMax>()).MinMaxInfo);
                result
            }
            MUIM_Show => {
                let result = DoSuperMethodA(cl, obj, msg);
                (*this).show(&area);
                result
            }
            MUIM_Hide => {
                (*this).hide(&area);
                DoSuperMethodA(cl, obj, msg)
            }
            MUIM_Draw => {
                let result = DoSuperMethodA(cl, obj, msg);
                (*this).draw(&area, (*msg.cast::<MUIP_Draw>()).flags);
                result
            }
            // Sent for our own handlers only, so not on to the superclass.
            MUIM_HandleEvent => {
                if area.get_super(MUIA_Disabled) != 0 {
                    return 0;
                }
                let event = &*msg.cast::<MUIP_HandleEvent>();
                (*this).handle_event(&area, event.imsg.as_ref(), event.muikey) as IPTR
            }
            _ => match (*this).method(&area, msg) {
                Some(result) => result,
                None => DoSuperMethodA(cl, obj, msg),
            },
        };
        let redraw = area.redraw.get();
        if redraw != 0 {
            MUI_Redraw(obj, redraw);
        }
        result
    }
}

/// A tag list, read as (tag, value) pairs; TAG_IGNORE, TAG_MORE and
/// TAG_SKIP are followed as utility.library's NextTagItem does.
#[derive(Clone, Copy)]
pub struct Tags(pub *const TagItem);

impl Iterator for Tags {
    type Item = (Tag, IPTR);

    fn next(&mut self) -> Option<(Tag, IPTR)> {
        unsafe {
            loop {
                if self.0.is_null() {
                    return None;
                }
                let item = *self.0;
                match item.ti_Tag {
                    TAG_DONE => return None,
                    TAG_IGNORE => self.0 = self.0.add(1),
                    TAG_MORE => self.0 = item.ti_Data as *const TagItem,
                    TAG_SKIP => self.0 = self.0.add(1 + item.ti_Data as usize),
                    tag => {
                        self.0 = self.0.add(1);
                        return Some((tag, item.ti_Data));
                    }
                }
            }
        }
    }
}

/// The object a method runs for, as C's _mleft(obj) and friends see it. The
/// sizes are valid while drawing, the render info between setup and cleanup.
pub struct Area {
    cl: *mut IClass,
    obj: *mut Object,
    redraw: Cell<ULONG>,
}

impl Area {
    fn new(cl: *mut IClass, obj: *mut Object) -> Area {
        Area { cl, obj, redraw: Cell::new(0) }
    }

    pub fn object(&self) -> *mut Object {
        self.obj
    }

    fn data(&self) -> &MUI_AreaData {
        unsafe { &(*self.obj.cast::<__dummyAreaData__>()).mad }
    }

    /// MUI_Redraw once the method running has returned.
    pub fn redraw(&self, flags: ULONG) {
        self.redraw.set(self.redraw.get() | flags);
    }

    pub fn left(&self) -> i32 {
        self.data().mad_Box.Left as i32
    }
    pub fn top(&self) -> i32 {
        self.data().mad_Box.Top as i32
    }
    pub fn width(&self) -> i32 {
        self.data().mad_Box.Width as i32
    }
    pub fn height(&self) -> i32 {
        self.data().mad_Box.Height as i32
    }
    /// Inside the frame and spacing.
    pub fn mleft(&self) -> i32 {
        self.left() + self.data().mad_addleft as i32
    }
    pub fn mtop(&self) -> i32 {
        self.top() + self.data().mad_addtop as i32
    }
    pub fn mwidth(&self) -> i32 {
        self.width() - self.data().mad_subwidth as i32
    }
    pub fn mheight(&self) -> i32 {
        self.height() - self.data().mad_subheight as i32
    }
    pub fn mright(&self) -> i32 {
        self.mleft() + self.mwidth() - 1
    }
    pub fn mbottom(&self) -> i32 {
        self.mtop() + self.mheight() - 1
    }
    pub fn contains(&self, x: i32, y: i32) -> bool {
        (self.mleft()..=self.mright()).contains(&x) && (self.mtop()..=self.mbottom()).contains(&y)
    }

    /// Drawn pressed in: a button held down, or a toggle that is on.
    pub fn selected(&self) -> bool {
        self.get_super(MUIA_Selected) != 0
    }

    /// An attribute as the superclass has it: OM_GET on the object itself
    /// would run its `get` inside the method that is running.
    fn get_super(&self, attr: Tag) -> IPTR {
        let mut value: IPTR = 0;
        unsafe { DoSuperMethodA(self.cl, self.obj, method![OM_GET, attr, &raw mut value].as_mut_ptr() as Msg) };
        value
    }

    pub fn font(&self) -> *mut TextFont {
        self.data().mad_Font
    }

    /// The width of `text` in the object's font; also in ask_min_max, before
    /// there is a RastPort to draw in.
    pub fn text_length(&self, text: &[u8]) -> i32 {
        let mut rp: RastPort = unsafe { mem::zeroed() };
        unsafe { InitRastPort(&mut rp) };
        let gfx = Gfx { rp: &mut rp };
        gfx.set_font(self.font());
        gfx.text_length(text)
    }

    pub fn render_info(&self) -> Option<&MUI_RenderInfo> {
        unsafe { self.data().mad_RenderInfo.as_ref() }
    }

    /// The window object, between setup and cleanup.
    pub fn window_object(&self) -> *mut Object {
        self.render_info().map_or(ptr::null_mut(), |mri| mri.mri_WindowObject)
    }

    /// One of the MUI pens (MPEN_TEXT and the like), between setup and cleanup.
    pub fn pen(&self, which: MPen) -> ULONG {
        self.render_info().map_or(0, |mri| unsafe { *mri.mri_Pens.add(which as usize) } as ULONG)
    }

    /// Drawing in the object's window, between show and hide.
    pub fn rast_port(&self) -> Option<Gfx> {
        let rp = self.render_info().map_or(ptr::null_mut(), |mri| mri.mri_RastPort);
        (!rp.is_null()).then_some(Gfx { rp })
    }

    /// A pen for a MUI pen spec such as "r<red>,<green>,<blue>" (32 bit hex
    /// each) or "m<n>"; give it back with `release_pen` in cleanup.
    pub fn obtain_pen(&self, spec: &CStr) -> Option<Pen> {
        let mri = self.data().mad_RenderInfo;
        let bytes = spec.to_bytes_with_nul();
        if mri.is_null() || bytes.len() > 32 {
            return None;
        }
        let mut penspec = MUI_PenSpec { buf: [0; 32] };
        penspec.buf[..bytes.len()].copy_from_slice(bytes);
        let pen = unsafe { MUI_ObtainPen(mri, &mut penspec, 0) };
        (pen != -1).then_some(Pen(pen))
    }

    pub fn release_pen(&self, pen: Pen) {
        let mri = self.data().mad_RenderInfo;
        if !mri.is_null() {
            unsafe { MUI_ReleasePen(mri, pen.0) };
        }
    }

    /// Adds `handler` to the window, in setup; it must stay where it is
    /// (in the class's value) until `remove_handler`, in cleanup.
    pub fn add_handler(&self, handler: &mut EventHandler) {
        let window = self.window_object();
        if window.is_null() || handler.added {
            return;
        }
        handler.node.ehn_Object = self.obj;
        handler.node.ehn_Class = self.cl;
        unsafe {
            DoMethodA(window, method![MUIM_Window_AddEventHandler, ptr::addr_of_mut!(handler.node)].as_mut_ptr() as Msg)
        };
        handler.added = true;
    }

    pub fn remove_handler(&self, handler: &mut EventHandler) {
        let window = self.window_object();
        if window.is_null() || !handler.added {
            return;
        }
        unsafe {
            DoMethodA(window, method![MUIM_Window_RemEventHandler, ptr::addr_of_mut!(handler.node)].as_mut_ptr() as Msg)
        };
        handler.added = false;
    }
}

/// A pen from `Area::obtain_pen`.
#[derive(Clone, Copy)]
pub struct Pen(LONG);

impl Pen {
    /// The pen number for drawing (MUIPEN()).
    pub fn number(self) -> ULONG {
        (self.0 & 0xffff) as ULONG
    }
}

/// The input events an object asks for, MUI_EventHandlerNode.
pub struct EventHandler {
    node: MUI_EventHandlerNode,
    added: bool,
}

impl EventHandler {
    /// `events` are IDCMP classes; handlers of higher `priority` see events
    /// first. A hidden object gets none.
    pub fn new(events: ULONG, priority: i8) -> EventHandler {
        let mut node: MUI_EventHandlerNode = unsafe { mem::zeroed() };
        node.ehn_Events = events;
        node.ehn_Priority = priority;
        node.ehn_Flags = MUI_EHF_GUIMODE as _;
        EventHandler { node, added: false }
    }
}

/// graphics.library on an object's RastPort. It is the window's, shared by
/// every object in it, so set what the drawing depends on (pen, font,
/// style, draw mode) rather than trust what the last one left.
pub struct Gfx {
    rp: *mut RastPort,
}

impl Gfx {
    pub fn set_apen(&self, pen: ULONG) {
        unsafe { SetAPen(self.rp, pen as UBYTE) }
    }

    pub fn set_font(&self, font: *mut TextFont) {
        unsafe { SetFont(self.rp, font) }
    }

    /// FSF_BOLD and the like; `enable` the styles to change (0xff for all).
    pub fn set_soft_style(&self, style: ULONG, enable: ULONG) {
        unsafe { SetSoftStyle(self.rp, style, enable) };
    }

    pub fn set_drmd(&self, mode: ULONG) {
        unsafe { SetDrMd(self.rp, mode as UBYTE) }
    }

    pub fn rect_fill(&self, x0: i32, y0: i32, x1: i32, y1: i32) {
        unsafe { RectFill(self.rp, x0 as WORD, y0 as WORD, x1 as WORD, y1 as WORD) }
    }

    pub fn move_to(&self, x: i32, y: i32) {
        unsafe { Move(self.rp, x as WORD, y as WORD) }
    }

    /// Draws ISO-8859-1 text at the pen position, which is its baseline.
    pub fn text(&self, text: &[u8]) {
        unsafe { Text(self.rp, text.as_ptr().cast(), text.len() as WORD) }
    }

    pub fn text_length(&self, text: &[u8]) -> i32 {
        unsafe { TextLength(self.rp, text.as_ptr().cast(), text.len() as WORD) as i32 }
    }
}
