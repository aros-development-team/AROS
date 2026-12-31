// Copyright (C) 2026, The AROS Development Team. All rights reserved.

//! Zune classes written in Rust (aros-mui-sys's `MuiClass`). Click in the
//! pad, clear it with C or the button, and disable it. Quitting prints what
//! ran and whether every object was dropped and every handler removed.

#![allow(non_upper_case_globals)]

use std::process::ExitCode;
use std::sync::atomic::{AtomicU32, Ordering::Relaxed};

use aros_mui_sys::*;

const MUIA_Pad_Clicks: Tag = TAG_USER | 0x0c03_0001; // [.SG]
const MUIM_Pad_Clear: ULONG = TAG_USER | 0x0c03_0002;

const SIGBREAKF_CTRL_C: ULONG = 1 << 12;
const KEY_C: UWORD = 0x33;
const MARK: i32 = 4;
const BAR: i32 = 8;

struct Counts {
    made: AtomicU32,
    dropped: AtomicU32,
    setup: AtomicU32,
    cleanup: AtomicU32,
    draw: AtomicU32,
    clicks: AtomicU32,
    keys: AtomicU32,
    clears: AtomicU32,
    toggles: AtomicU32,
}

static COUNTS: Counts = Counts {
    made: AtomicU32::new(0),
    dropped: AtomicU32::new(0),
    setup: AtomicU32::new(0),
    cleanup: AtomicU32::new(0),
    draw: AtomicU32::new(0),
    clicks: AtomicU32::new(0),
    keys: AtomicU32::new(0),
    clears: AtomicU32::new(0),
    toggles: AtomicU32::new(0),
};

fn count(counter: &AtomicU32) {
    counter.fetch_add(1, Relaxed);
}

/// An area that marks where it was clicked.
struct Pad {
    marks: Vec<(i32, i32)>,
    pen: Option<Pen>,
    events: EventHandler,
}

impl MuiClass for Pad {
    const SUPER: &'static [u8] = MUIC_Area;

    fn new(_area: &Area, _tags: Tags) -> Option<Self> {
        count(&COUNTS.made);
        Some(Pad { marks: Vec::new(), pen: None, events: EventHandler::new(IDCMP_MOUSEBUTTONS | IDCMP_RAWKEY, 0) })
    }

    fn set(&mut self, area: &Area, tag: Tag, value: IPTR) {
        if tag == MUIA_Pad_Clicks {
            self.marks.truncate(value as usize);
            area.redraw(MADF_DRAWOBJECT);
        }
    }

    fn get(&self, _area: &Area, tag: Tag) -> Option<IPTR> {
        (tag == MUIA_Pad_Clicks).then_some(self.marks.len() as IPTR)
    }

    fn setup(&mut self, area: &Area) -> bool {
        count(&COUNTS.setup);
        self.pen = area.obtain_pen(c"rffffffff,40404040,00000000");
        area.add_handler(&mut self.events);
        true
    }

    fn cleanup(&mut self, area: &Area) {
        count(&COUNTS.cleanup);
        area.remove_handler(&mut self.events);
        if let Some(pen) = self.pen.take() {
            area.release_pen(pen);
        }
    }

    fn ask_min_max(&mut self, area: &Area, minmax: &mut MUI_MinMax) {
        let width = area.text_length(b"000 clicks") as WORD;
        minmax.MinWidth += width;
        minmax.DefWidth += 3 * width;
        minmax.MaxWidth = MUI_MAXMAX as WORD;
        minmax.MinHeight += 40;
        minmax.DefHeight += 100;
        minmax.MaxHeight = MUI_MAXMAX as WORD;
    }

    fn draw(&mut self, area: &Area, _flags: ULONG) {
        count(&COUNTS.draw);
        let Some(gfx) = area.rast_port() else { return };
        gfx.set_drmd(JAM1);
        gfx.set_apen(self.pen.map_or_else(|| area.pen(MPEN_FILL), Pen::number));
        for &(x, y) in &self.marks {
            let (x, y) = (area.mleft() + x, area.mtop() + y);
            gfx.rect_fill(
                (x - MARK).max(area.mleft()),
                (y - MARK).max(area.mtop()),
                (x + MARK).min(area.mright()),
                (y + MARK).min(area.mbottom()),
            );
        }
        gfx.set_apen(area.pen(MPEN_TEXT));
        gfx.set_font(area.font());
        gfx.set_soft_style(0, 0xff);
        gfx.move_to(area.mleft(), area.mtop() + unsafe { (*area.font()).tf_Baseline } as i32);
        gfx.text(format!("{} clicks", self.marks.len()).as_bytes());
    }

    fn handle_event(&mut self, area: &Area, imsg: Option<&IntuiMessage>, _muikey: LONG) -> ULONG {
        let Some(imsg) = imsg else { return 0 };
        let (x, y) = (imsg.MouseX as i32, imsg.MouseY as i32);
        match imsg.Class {
            IDCMP_MOUSEBUTTONS if imsg.Code as ULONG == SELECTDOWN && area.contains(x, y) => {
                count(&COUNTS.clicks);
                self.marks.push((x - area.mleft(), y - area.mtop()));
            }
            IDCMP_RAWKEY if imsg.Code == KEY_C => {
                count(&COUNTS.keys);
                self.marks.clear();
            }
            _ => return 0,
        }
        area.redraw(MADF_DRAWOBJECT);
        MUI_EventHandlerRC_Eat as ULONG
    }

    fn method(&mut self, area: &Area, msg: Msg) -> Option<IPTR> {
        if unsafe { (*msg).MethodID } != MUIM_Pad_Clear {
            return None;
        }
        count(&COUNTS.clears);
        self.marks.clear();
        area.redraw(MADF_DRAWOBJECT);
        Some(1)
    }
}

impl Drop for Pad {
    fn drop(&mut self) {
        count(&COUNTS.dropped);
    }
}

/// A text that shows with a bar whether it is selected.
struct Toggle;

impl MuiClass for Toggle {
    const SUPER: &'static [u8] = MUIC_Text;

    fn new(_area: &Area, _tags: Tags) -> Option<Self> {
        count(&COUNTS.made);
        Some(Toggle)
    }

    fn set(&mut self, area: &Area, tag: Tag, _value: IPTR) {
        if tag == MUIA_Selected {
            count(&COUNTS.toggles);
            area.redraw(MADF_DRAWOBJECT);
        }
    }

    // The bar on the left, and as much on the right of the centred text.
    fn ask_min_max(&mut self, _area: &Area, minmax: &mut MUI_MinMax) {
        for width in [&mut minmax.MinWidth, &mut minmax.DefWidth] {
            *width += 3 * BAR as WORD;
        }
        minmax.MaxWidth = MUI_MAXMAX as WORD;
    }

    fn draw(&mut self, area: &Area, _flags: ULONG) {
        let Some(gfx) = area.rast_port() else { return };
        gfx.set_drmd(JAM1);
        gfx.set_apen(area.pen(if area.selected() { MPEN_FILL } else { MPEN_SHADOW }));
        gfx.rect_fill(area.mleft(), area.mtop(), area.mleft() + BAR - 1, area.mbottom());
    }
}

impl Drop for Toggle {
    fn drop(&mut self) {
        count(&COUNTS.dropped);
    }
}

/// Not an Area: `create` has to refuse it.
struct NotAnArea;

impl MuiClass for NotAnArea {
    const SUPER: &'static [u8] = MUIC_Window;

    fn new(_area: &Area, _tags: Tags) -> Option<Self> {
        None
    }
}

unsafe fn run(pad_class: &CustomClass<Pad>, toggle_class: &CustomClass<Toggle>) -> bool {
    unsafe {
        let pad = pad_class.new_object(tags![MUIA_Frame => MUIV_Frame_Text, MUIA_Background => MUII_TextBack].as_mut_ptr());
        let toggle = toggle_class.new_object(
            tags![
                MUIA_Text_Contents => c"Disable",
                MUIA_Text_PreParse => c"\x1bc",
                MUIA_Frame => MUIV_Frame_Button,
                MUIA_InputMode => MUIV_InputMode_Toggle,
                MUIA_ShowSelState => false,
            ]
            .as_mut_ptr(),
        );
        let clear = simple_button(c"Clear");
        let window = obj!(Window {
            MUIA_Window_Title => c"Rust MUI class",
            MUIA_Window_ID => 0x5255_5354u32,
            WindowContents => obj!(VGroup {
                Child => pad,
                Child => obj!(HGroup { Child => toggle, Child => clear }),
            }),
        });
        let app = obj!(Application {
            MUIA_Application_Title => c"muiclass",
            MUIA_Application_Base => c"MUICLASS",
            SubWindow => window,
        });
        if app.is_null() {
            println!("no application object");
            return false;
        }

        let quit = MUIV_Application_ReturnID_Quit;
        DoMethodA(
            window,
            method!(MUIM_Notify, MUIA_Window_CloseRequest, true, MUIV_Notify_Application, 2u32,
                MUIM_Application_ReturnID, quit)
            .as_mut_ptr() as Msg,
        );
        DoMethodA(
            toggle,
            method!(MUIM_Notify, MUIA_Selected, MUIV_EveryTime, pad, 3u32, MUIM_Set, MUIA_Disabled, MUIV_TriggerValue)
                .as_mut_ptr() as Msg,
        );
        DoMethodA(clear, method!(MUIM_Notify, MUIA_Pressed, false, pad, 1u32, MUIM_Pad_Clear).as_mut_ptr() as Msg);

        SetAttrsA(window.cast(), tags![MUIA_Window_Open => true].as_mut_ptr());
        let mut open: IPTR = 0;
        GetAttr(MUIA_Window_Open, window, &mut open);

        let mut signals: ULONG = 0;
        while open != 0 {
            let id = DoMethodA(app, method!(MUIM_Application_NewInput, &raw mut signals).as_mut_ptr() as Msg);
            if id as LONG == quit as LONG {
                break;
            }
            if signals != 0 {
                signals = Wait(signals | SIGBREAKF_CTRL_C);
                if signals & SIGBREAKF_CTRL_C != 0 {
                    break;
                }
            }
        }

        let mut clicks: IPTR = 0;
        GetAttr(MUIA_Pad_Clicks, pad, &mut clicks);
        println!("marks left: {clicks}");
        SetAttrsA(window.cast(), tags![MUIA_Window_Open => false].as_mut_ptr());
        MUI_DisposeObject(app);
        open != 0
    }
}

fn main() -> ExitCode {
    let refused = unsafe { CustomClass::<NotAnArea>::create() }.is_none();
    println!("subclass of Window refused: {refused}");

    let (pad, toggle) = unsafe { (CustomClass::<Pad>::create(), CustomClass::<Toggle>::create()) };
    let (Some(pad), Some(toggle)) = (pad, toggle) else {
        println!("cannot make the classes");
        return ExitCode::FAILURE;
    };
    let ran = unsafe { run(&pad, &toggle) };

    let c = &COUNTS;
    println!("setup {:?} cleanup {:?} draw {:?}", c.setup, c.cleanup, c.draw);
    println!("clicks {:?} keys {:?} clears {:?} toggles {:?}", c.clicks, c.keys, c.clears, c.toggles);
    println!("made {:?} dropped {:?}", c.made, c.dropped);
    let balanced = c.made.load(Relaxed) == c.dropped.load(Relaxed) && c.setup.load(Relaxed) == c.cleanup.load(Relaxed);
    if refused && ran && balanced && c.draw.load(Relaxed) > 0 {
        println!("ok");
        ExitCode::SUCCESS
    } else {
        println!("FAILED");
        ExitCode::FAILURE
    }
}
