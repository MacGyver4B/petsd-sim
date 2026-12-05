//! C-Schnittstelle fuer petsdsim (simavr): ein Bedienfeld je Prozess

use std::ffi::{c_char, CStr};
use std::sync::Mutex;

use crate::{hold_keys, new_panel, serve, I2cDev, Link};

struct Ctx {
    link: Link,
    i2c: I2cDev,
}

static CTX: Mutex<Option<Ctx>> = Mutex::new(None);

fn with<R>(f: impl FnOnce(&mut Ctx) -> R, dflt: R) -> R {
    match CTX.lock().unwrap().as_mut() {
        Some(c) => f(c),
        None => dflt,
    }
}

/// Bedienfeld anlegen; port 0 = ohne Webseite; hold: Tasten ab Start
/// ("PREV", "NEXT+SEL") oder NULL
#[no_mangle]
pub extern "C" fn psdpanel_init(port: u16, hold: *const c_char, verbose: u32) {
    let p = new_panel();
    if !hold.is_null() {
        let h = unsafe { CStr::from_ptr(hold) }.to_string_lossy().into_owned();
        hold_keys(&p, &h);
    }
    if port != 0 {
        serve(p.clone(), port);
    }
    *CTX.lock().unwrap() = Some(Ctx { link: Link::new(p.clone()), i2c: I2cDev::new(p, verbose) });
}

/// Pegel an E, RS und DB4-DB7 (Bit 0 = DB4)
#[no_mangle]
pub extern "C" fn psdpanel_lcd_pins(e: u8, rs: u8, nib: u8) {
    with(|c| c.link.lcd_pins(e != 0, rs != 0, nib), ())
}

/// LEDs: Bit 0 = BUSY (gruen), Bit 1 = DIRTY (rot)
#[no_mangle]
pub extern "C" fn psdpanel_leds(l: u8) {
    with(|c| c.link.leds(l), ())
}

/// I2C-Start mit 7-Bit-Adresse; 1 = ACK
#[no_mangle]
pub extern "C" fn psdpanel_i2c_start(addr: u8, read: u8) -> u8 {
    with(|c| c.i2c.start(addr, read != 0) as u8, 0)
}

#[no_mangle]
pub extern "C" fn psdpanel_i2c_write(byte: u8) -> u8 {
    with(|c| c.i2c.write(byte) as u8, 0)
}

#[no_mangle]
pub extern "C" fn psdpanel_i2c_read() -> u8 {
    with(|c| c.i2c.read(), 0xff)
}

#[no_mangle]
pub extern "C" fn psdpanel_i2c_stop() {
    with(|c| c.i2c.stop(), ())
}

/// jede simulierte Millisekunde; liefert die Tasten (Bit 0 SEL, 1 NEXT, 2 PREV)
#[no_mangle]
pub extern "C" fn psdpanel_tick(sim_ms: f64) -> u8 {
    with(|c| { c.link.tick(sim_ms); c.link.keys() }, 0)
}

/// Spannung der Tastenleiter in mV fuer die Tasten
#[no_mangle]
pub extern "C" fn psdpanel_key_mv(keys: u8) -> u32 {
    crate::key_mv(keys)
}

/// ATtiny25-Register IO_IEC (Freigabe des IEC-Ports J4)
#[no_mangle]
pub extern "C" fn psdpanel_io_iec() -> u8 {
    with(|c| c.link.io_iec() as u8, 1)
}

// ------------------------------------------------------------------------
// Bedienfeld als Objekt (je Knoten eines, fuer libpsdnode). Die globalen
// Funktionen oben bleiben fuer aeltere Benutzer.

/// Ein Bedienfeld: LCD, Tasten, LEDs, ATtiny25 und DS3231
pub struct PanelObj {
    link: Link,
    i2c: I2cDev,
}

/// Bedienfeld anlegen. port 0 = ohne Webseite; hold: Tasten ab Start oder
/// NULL; rtc_epoch: DS3231 ab diesem Zeitpunkt (Unix-Sekunden, Ortszeit)
/// in simulierter Zeit, 0 = Uhr des Rechners
#[no_mangle]
pub extern "C" fn psdpanel_new(port: u16, hold: *const c_char, verbose: u32, rtc_epoch: i64) -> *mut PanelObj {
    let p = new_panel();
    crate::set_rtc_start(&p, if rtc_epoch != 0 { Some(rtc_epoch) } else { None });
    if !hold.is_null() {
        let h = unsafe { CStr::from_ptr(hold) }.to_string_lossy().into_owned();
        hold_keys(&p, &h);
    }
    if port != 0 {
        serve(p.clone(), port);
    }
    let mut link = Link::new(p.clone());
    link.dump = false;              // Anzeige geht ueber psdpanel_text an den Host
    Box::into_raw(Box::new(PanelObj { link, i2c: I2cDev::new(p, verbose) }))
}

#[no_mangle]
pub extern "C" fn psdpanel_free(o: *mut PanelObj) {
    if !o.is_null() {
        drop(unsafe { Box::from_raw(o) });
    }
}

fn obj<'a>(o: *mut PanelObj) -> Option<&'a mut PanelObj> {
    unsafe { o.as_mut() }
}

#[no_mangle]
pub extern "C" fn psdpanel_obj_lcd_pins(o: *mut PanelObj, e: u8, rs: u8, nib: u8) {
    if let Some(o) = obj(o) { o.link.lcd_pins(e != 0, rs != 0, nib) }
}

#[no_mangle]
pub extern "C" fn psdpanel_obj_leds(o: *mut PanelObj, l: u8) {
    if let Some(o) = obj(o) { o.link.leds(l) }
}

#[no_mangle]
pub extern "C" fn psdpanel_obj_i2c_start(o: *mut PanelObj, addr: u8, read: u8) -> u8 {
    obj(o).map(|o| o.i2c.start(addr, read != 0) as u8).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn psdpanel_obj_i2c_write(o: *mut PanelObj, byte: u8) -> u8 {
    obj(o).map(|o| o.i2c.write(byte) as u8).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn psdpanel_obj_i2c_read(o: *mut PanelObj) -> u8 {
    obj(o).map(|o| o.i2c.read()).unwrap_or(0xff)
}

#[no_mangle]
pub extern "C" fn psdpanel_obj_i2c_stop(o: *mut PanelObj) {
    if let Some(o) = obj(o) { o.i2c.stop() }
}

/// jede simulierte Millisekunde; liefert die Tasten (Bit 0 SEL, 1 NEXT, 2 PREV)
#[no_mangle]
pub extern "C" fn psdpanel_obj_tick(o: *mut PanelObj, sim_ms: f64) -> u8 {
    obj(o).map(|o| { o.link.tick(sim_ms); o.link.keys() }).unwrap_or(0)
}

/// Anzeige als UTF-8 (4 Zeilen, '\n' dazwischen) nach buf, mit 0 am Ende;
/// Rueckgabe: Laenge ohne die 0 (abgeschnitten auf len - 1)
#[no_mangle]
pub extern "C" fn psdpanel_obj_text(o: *mut PanelObj, buf: *mut c_char, len: usize) -> usize {
    let Some(o) = obj(o) else { return 0 };
    if buf.is_null() || len == 0 { return 0; }
    let t = o.link.p.lock().unwrap().lcd.text();
    let mut b = t.as_bytes();
    if b.len() > len - 1 {
        let mut n = len - 1;
        while n > 0 && !t.is_char_boundary(n) { n -= 1; }
        b = &b[..n];
    }
    unsafe {
        std::ptr::copy_nonoverlapping(b.as_ptr(), buf as *mut u8, b.len());
        *buf.add(b.len()) = 0;
    }
    b.len()
}

/// Cursor: Zeile und Spalte (0-basiert, -1 ausserhalb der Anzeige),
/// line = Unterstrich (C), blink = Blinkblock (B) im Display-Control
#[no_mangle]
pub extern "C" fn psdpanel_obj_cursor(o: *mut PanelObj, row: *mut i32, col: *mut i32,
                                      line: *mut i32, blink: *mut i32) {
    let (mut r, mut c, mut l, mut b) = (-1, -1, 0, 0);
    if let Some(o) = obj(o) {
        let s = o.link.p.lock().unwrap();
        if let Some((y, x)) = s.lcd.addr_pos() {
            r = y as i32;
            c = x as i32;
        }
        l = s.lcd.cur_line as i32;
        b = s.lcd.cur_blink as i32;
    }
    unsafe {
        if !row.is_null() { *row = r; }
        if !col.is_null() { *col = c; }
        if !line.is_null() { *line = l; }
        if !blink.is_null() { *blink = b; }
    }
}

/// ATtiny25-Register IO_IEC (Freigabe des IEC-Ports J4)
#[no_mangle]
pub extern "C" fn psdpanel_obj_io_iec(o: *mut PanelObj) -> u8 {
    obj(o).map(|o| o.link.io_iec() as u8).unwrap_or(1)
}
