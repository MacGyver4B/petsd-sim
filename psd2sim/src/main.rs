//! psd2sim - petSD2+IEC-Firmware (RP2350B) in picoem an simlink-Bussen
//!
//!   psd2sim [-v] [-l vorausschau_us] [-s sdkarte.img] firmware.bin ieeebus [iecbus]
//!
//! Wie petsdsim (simavr) eine Kopplung mit Vorausschau: Eingaenge vom Bus
//! wirken L spaeter auf den RP2350, dafuer darf er bis Fortschritt der
//! anderen + L rechnen. Nachgebildet auf Pin-Ebene:
//!   IEEE: SN75160/75161 (DC = high, Geraet), Pins je Board (struct Pins):
//!     XXL: 16-23 D1-D8, 26 TE, 27 ATN, 28 IFC, 29 REN, 30 EOI, 31 DAV, 32 NRFD,
//!     33 NDAC, 34 SRQ
//!   IEC: 39-42 CLK/DATA/ATN/SRQ ueber 74LVC14A (invertiert),
//!     43-47 CLK/DATA/ATN/SRQ/RESET ueber 74LS07 (Pin low = Leitung low)
//! Ein Controller-Ausgang zieht die Leitung, wenn der Pin getrieben und low
//! ist; ein offener Pin gilt am TTL-Eingang des Treibers als high.
//!
//! -b dip40: Belegung des petSD2 im DIP40-Sockel des petSD+ (Board
//!   petsd2_dip40): kein REN/SRQ am IEEE-Bus, D1-D8 an 32-39, IEC ein
//!   46/47/21/23, aus 41-45,
//!   Kartenschalter/Schreibschutz an GPIO 15/9, dazu das Bedienfeld (LCD,
//!   Tasten, ATtiny25, DS3231, panel.rs) mit Webseite auf -w Port (8488).
//!   -k PREV|NEXT|SEL haelt Tasten ab dem Start (z. B. PREV = Diagnose).
//!   -r A00|A02 waehlt den Zeichensatz des LCD (Vorgabe A00, passend zu
//!   CONFIG_LCD_ROM_A02 der Firmware).
//!
//! Fehlersuche: PSD2_SOLO=ms (ohne Bus), PSD2_PEEK=adr,... (Speicherworte am
//! Ende von PSD2_SOLO), PSD2_MMIO=1 (MMIO-Spur von picoem auf stdout),
//! PSD2_LCDDUMP=1 (jede Aenderung der Anzeige).

use std::os::raw::{c_char, c_int};
use std::sync::atomic::Ordering;

use rp2350_emu::{Config, Emulator, EmulatorBuilder, Package};

mod panel;

/// Pinbelegung des Boards
struct Pins {
    d_base: u32,          // D1-D8 zusammenhaengend
    te: u32,
    atn: u32,
    ifc: u32,
    eoi: u32,
    dav: u32,
    nrfd: u32,
    ndac: u32,
    ren: Option<u32>,
    srq: Option<u32>,
    iec_in: [u32; 4],     // CLK, DATA, ATN, SRQ (74LVC14A)
    iec_out: [u32; 5],    // CLK, DATA, ATN, SRQ, RESET
    sd_cd_wp: Option<(u32, u32)>,
}

impl Pins {
    fn xxl() -> Self {
        Pins { d_base: 16, te: 26, atn: 27, ifc: 28, eoi: 30, dav: 31, nrfd: 32, ndac: 33,
               ren: Some(29), srq: Some(34), iec_in: [39, 40, 41, 42],
               iec_out: [43, 44, 45, 46, 47], sd_cd_wp: None }
    }
    fn dip40() -> Self {
        // wie pico/boards/petsd2_dip40.h
        Pins { d_base: 32, te: 29, atn: 28, ifc: 12, eoi: 27, dav: 26, nrfd: 24, ndac: 25,
               ren: None, srq: None, iec_in: [46, 47, 21, 23],
               iec_out: [41, 42, 43, 44, 45], sd_cd_wp: Some((15, 9)) }
    }
    /// alle IEEE-Eingaenge (ohne Bus: frei = high)
    fn ieee_mask(&self) -> u64 {
        let mut m = 0xffu64 << self.d_base;
        for p in [self.atn, self.ifc, self.eoi, self.dav, self.nrfd, self.ndac] {
            m |= 1 << p;
        }
        if let Some(r) = self.ren { m |= 1 << r; }
        m
    }
}

#[repr(C)]
struct SimlinkT {
    _p: [u8; 0],
}

const SIMLINK_BUS_IEEE: c_int = 0;
const SL_TYPE_PICOEM: u8 = 2;
const ATN: u8 = 0x01;
const DAV: u8 = 0x02;
const NRFD: u8 = 0x04;
const NDAC: u8 = 0x08;
const EOI: u8 = 0x10;
const SRQ: u8 = 0x20;
const IFC: u8 = 0x40;
const REN: u8 = 0x80;
const IEC_ATN: u8 = 0x01;
const IEC_CLK: u8 = 0x02;
const IEC_DATA: u8 = 0x04;
const IEC_SRQ: u8 = 0x08;
const IEC_RESET: u8 = 0x10;
const SIMLINK_BUS_IEC: c_int = 1;

extern "C" {
    fn simlink_open(name: *const c_char, bus: c_int, create: c_int, mask: u8) -> *mut SimlinkT;
    fn simlink_close(sl: *mut SimlinkT, unlink_bus: c_int);
    fn simlink_attach(sl: *mut SimlinkT, ty: u8, clockmaster: c_int) -> c_int;
    fn simlink_detach(sl: *mut SimlinkT, slot: c_int);
    fn simlink_set(sl: *mut SimlinkT, slot: c_int, t_ps: u64, pull: u8, data: u8);
    fn simlink_progress(sl: *mut SimlinkT, slot: c_int, t_ps: u64) -> c_int;
    fn simlink_start_time(sl: *mut SimlinkT, slot: c_int) -> u64;
    fn simlink_peers_progress(sl: *mut SimlinkT, slot: c_int, err: *mut c_int) -> u64;
    fn simlink_wait_peers(sl: *mut SimlinkT, slot: c_int, above: u64) -> u64;
    fn simlink_peek_others(sl: *mut SimlinkT, slot: c_int, t_ps: u64, data: *mut u8) -> u8;
    fn simlink_next_change(sl: *mut SimlinkT, slot: c_int, after: u64, upto: u64, t: *mut u64) -> c_int;
    fn simlink_others(sl: *mut SimlinkT, slot: c_int) -> c_int;
    fn sd_open(path: *const c_char, verbose: c_int) -> c_int;
    fn sd_blocks() -> std::os::raw::c_ulong;
    fn sd_present() -> c_int;
    fn sd_close();
    fn sd_select(ss: c_int);
    fn sd_xfer(b: u8) -> u8;
}

/// Postfach der Firmware (rp2350/emu.h): SD-Karte und Debugausgabe
const MBOX: u32 = 0x2008_0000;

static UART_QUIET: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
static UART_ALL: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
static SEEN_IDLE: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// Pin-Mitschnitt (picoem debug_pin_trace): PSD2_PINS=<Pinmaske hex>,
/// Ausgabe als CSV nach PSD2_PINS_FILE (Vorgabe psd2pins.csv). Nur fuer
/// Messlaeufe: kostet keine simulierte Zeit, macht die Simulation aber
/// etwa 40 % langsamer (PIO taktweise).
static TRACE: std::sync::Mutex<Option<std::io::BufWriter<std::fs::File>>> = std::sync::Mutex::new(None);

fn trace_init(emu: &mut Emulator) {
    let Ok(m) = std::env::var("PSD2_PINS") else { return };
    let mask = u64::from_str_radix(m.trim_start_matches("0x"), 16).expect("PSD2_PINS: Pinmaske hex");
    let name = std::env::var("PSD2_PINS_FILE").unwrap_or_else(|_| "psd2pins.csv".into());
    let mut f = std::io::BufWriter::new(std::fs::File::create(&name).expect("PSD2_PINS_FILE"));
    use std::io::Write;
    writeln!(f, "takt,pins,vorher,nachher,verursacher").unwrap();
    *TRACE.lock().unwrap() = Some(f);
    emu.debug_pin_trace(mask);
    eprintln!("psd2sim: Pin-Mitschnitt Maske {:#x} nach {}", mask, name);
}

fn trace_drain(emu: &mut Emulator) {
    let mut g = TRACE.lock().unwrap();
    let Some(f) = g.as_mut() else { return };
    use std::io::Write;
    use rp2350_emu::debug::PinCause;
    let mut n = 0;
    for c in emu.debug_take_pin_changes() {
        let who = match c.cause {
            PinCause::Sio => "sio".to_string(),
            PinCause::Pio { block, sm } => format!("pio{}.{}", block, sm),
            PinCause::External => "extern".to_string(),
            PinCause::Pad => "pad".to_string(),
        };
        writeln!(f, "{},{:#x},{:#x},{:#x},{}", c.cycle, c.pins, c.before, c.after, who).unwrap();
        n += 1;
    }
    if n > 0 {
        f.flush().unwrap();   // psd2sim wird am Testende per Signal beendet
    }
}

fn mbox_byte(emu: &Emulator, i: u32) -> u8 {
    let w = emu.peek(MBOX + 16 + (i & !3));
    (w >> ((i & 3) * 8)) as u8
}

/// Ein Zeichen der Debugausgabe (Semihosting oder altes Postfach)
fn log_char(emu: &Emulator, line: &mut String, c: char) {
    if c == '\n' {
        // Debug-Ausgabe der Firmware: nur die Startmeldungen bis zum
        // ersten "idle" und Zeilen "relay ...", alles andere nur mit -v oder PSD2_UART (jedes
        // Busbyte als Hexdump bremst sonst die Windows-Konsole und
        // damit die ganze Simulation)
        let quiet = UART_QUIET.load(Ordering::Relaxed);
        if line.trim_end_matches('\r') == "idle" {
            SEEN_IDLE.store(true, Ordering::Relaxed);
        }
        if !quiet && line.trim_end_matches('\r') == "idle"
            && !UART_ALL.load(Ordering::Relaxed) {
            UART_QUIET.store(true, Ordering::Relaxed);
        }
        // Relais-Meldungen (wenige Zeilen je LOAD/SAVE) immer zeigen
        if quiet && !line.contains("relay ") {
            line.clear();
            return;
        }
        if std::env::var("PSD2_CYC").is_ok() {
            eprintln!("petsd2 [{}]: {}", emu.cycles(), line.trim_end_matches('\r'));
        } else {
            eprintln!("petsd2: {}", line.trim_end_matches('\r'));
        }
        line.clear();
    } else {
        line.push(c);
    }
}

/// PSD2_SET="adresse=wert[,...]" (hex bzw. dez, je ein Byte): nach dem
/// Start der Firmware (erste Zeile "idle") in den RAM schreiben, z. B. den
/// Messschalter relay_force (Adresse aus der ELF per nm)
static POKED: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

fn pokes(emu: &mut Emulator) {
    if POKED.load(Ordering::Relaxed) || !SEEN_IDLE.load(Ordering::Relaxed) {
        return;
    }
    POKED.store(true, Ordering::Relaxed);
    let Ok(v) = std::env::var("PSD2_SET") else { return };
    for e in v.split(',') {
        let Some((a, w)) = e.split_once('=') else { continue };
        let num = |x: &str| if let Some(h) = x.trim().strip_prefix("0x") { u32::from_str_radix(h, 16) } else { x.trim().parse() };
        let (Ok(a), Ok(w)) = (num(a), num(w)) else { continue };
        let al = a & !3;
        let sh = (a & 3) * 8;
        let old = emu.peek(al);
        emu.poke(al, (old & !(0xff << sh)) | ((w & 0xff) << sh));
        eprintln!("psd2sim: {:#010x} = {}", a, w & 0xff);
    }
}

fn mbox(emu: &mut Emulator, line: &mut String) {
    trace_drain(emu);
    pokes(emu);
    // Debugausgabe per Semihosting (kostet keine simulierte Zeit)
    for c in emu.semihost_take_output() {
        log_char(emu, line, c as char);
    }
    let cmd = emu.peek(MBOX);
    if cmd == 0 {
        return;
    }
    let arg = emu.peek(MBOX + 4);
    let len = emu.peek(MBOX + 8).min(1024);
    match cmd {
        1 => unsafe { sd_select(arg as c_int) },
        2 => {
            let r = unsafe { sd_xfer(arg as u8) };
            emu.poke(MBOX + 12, r as u32);
        }
        3 => {
            for i in 0..len {
                let b = mbox_byte(emu, i);
                unsafe { sd_xfer(b) };
            }
        }
        4 => {
            let mut w = 0u32;
            for i in 0..len {
                let b = unsafe { sd_xfer(0xff) } as u32;
                w |= b << ((i & 3) * 8);
                if i & 3 == 3 || i + 1 == len {
                    emu.poke(MBOX + 16 + (i & !3), w);
                    w = 0;
                }
            }
        }
        5 => {
            for i in 0..len {
                let c = mbox_byte(emu, i) as char;
                log_char(emu, line, c);
            }
        }
        _ => eprintln!("psd2sim: unbekanntes Postfach-Kommando {}", cmd),
    }
    emu.poke(MBOX, 0);
}

/// Ein-/Ausgaben des RP2350 als 48-Bit-Masken (Wert, Ausgang aktiv)
fn pins_out(emu: &Emulator) -> (u64, u64) {
    let b = &emu.bus;
    let mut out_lo = b.sio.gpio_out & b.sio.gpio_oe;
    let mut oe_lo = b.sio.gpio_oe;
    let mut out_hi = b.sio.gpio_hi_out & b.sio.gpio_hi_oe;
    let mut oe_hi = b.sio.gpio_hi_oe;
    for pio in &b.pio {
        let (po_lo, po_hi) = pio.local_to_physical_pins(pio.pad_out);
        let (pe_lo, pe_hi) = pio.local_to_physical_pins(pio.pad_oe);
        out_lo = (out_lo & !pe_lo) | (po_lo & pe_lo);
        out_hi = (out_hi & !pe_hi) | (po_hi & pe_hi);
        oe_lo |= pe_lo;
        oe_hi |= pe_hi;
    }
    (
        (out_lo as u64) | ((out_hi as u64) << 32),
        (oe_lo as u64) | ((oe_hi as u64) << 32),
    )
}

fn pulled(out: u64, oe: u64, pin: u32) -> bool {
    (oe >> pin) & 1 == 1 && (out >> pin) & 1 == 0
}

fn high(out: u64, oe: u64, pin: u32) -> bool {
    (oe >> pin) & 1 == 1 && (out >> pin) & 1 == 1
}

/// Ein simlink-Bus der Bruecke
struct Bus {
    sl: *mut SimlinkT,
    slot: c_int,
    iec: bool,
    off: u64,               // Busstartzeit (Buszeit = Emulatorzeit + off)
    pub_pull: u8,
    pub_data: u8,
    pub_valid: bool,
    ext_pull: u8,           // andere Teilnehmer (bereits angewandt)
    ext_data: u8,
    last_ext: u64,          // Buszeit der letzten ausgewerteten Aenderung
    warn_peek: u64,         // Zaehler: Zustand nur an der Fortschrittsgrenze gesehen
    pend: std::collections::VecDeque<(u64, u8, u8)>,   // (Emulatorzeit, pull, data)
    // Fast Serial (nur IEC). VICE reicht Bytes weiter, ueber simlink schaltet
    // jedes Byte das SRQ-Bit um, der Wert steht in den Daten. Auf der Leitung
    // (C128-Schaltplan, wie 1571/1581): SRQ = CNT der 6526, Ruhe high, Bit
    // bei steigender Flanke gueltig, MSB zuerst; DATA = SP, 1 = high.
    fast_in: std::collections::VecDeque<(u64, u8)>,   // (Startzeit, Byte) zum Laufwerk -> RP
    fast_out_on: bool,      // RP taktet gerade ein Byte aus
    fast_out_n: u8,         // davon schon empfangene Bits
    fast_out_b: u8,
    fast_srq_prev: bool,    // SRQ-Ausgang beim letzten publish gezogen
    pub_fast: u8,           // SRQ-Umschaltbit fuer simlink
    pub_fast_d: u8,         // letztes gesendetes Fast-Byte
}

/// Bitzeit des Laufwerks (6526 Timer A = 6 bei 2 MHz: 7 Takte je Unterlauf,
/// zwei Unterlaeufe je Bit) in ps
const FS_BIT_PS: u64 = 7_000_000;

impl Bus {
    /// Pegel der Fast-Serial-Leitungen zum Zeitpunkt t: Some((SRQ low, DATA low))
    /// solange ein Byte vom Laufwerk ausgegeben wird
    fn fast_wave(&mut self, t: u64) -> Option<(bool, bool)> {
        while let Some(&(st, _)) = self.fast_in.front() {
            if t >= st + 8 * FS_BIT_PS {
                self.fast_in.pop_front();
            } else {
                break;
            }
        }
        let &(st, b) = self.fast_in.front()?;
        if t < st {
            return None;
        }
        let k = (t - st) / FS_BIT_PS;               // Bit 0..7, MSB zuerst
        let bit = (b >> (7 - k)) & 1;
        let first_half = (t - st) % FS_BIT_PS < FS_BIT_PS / 2;
        Some((first_half, bit == 0))
    }
}

struct Bridge {
    verbose: u32,
    bus: Vec<Bus>,
    pins: Pins,
    panel: Option<panel::PanelLink>,
    next_tick: f64,
    card: bool,      // Karte steckt (USB-Stick nicht gezogen)
    te: Option<bool>, // zuletzt gesehenes TE der 7516x
}

impl Bridge {
    /// Buszustand (andere + eigene Leitungen) auf die Eingangspins
    fn apply(&mut self, emu: &mut Emulator, t: u64) {
        let (out, oe) = pins_out(emu);
        let fw: Vec<Option<(bool, bool)>> = self.bus.iter_mut().map(|b| b.fast_wave(t)).collect();
        let mut val: u64 = 0;
        let mut mask: u64 = 0;
        {
            let mut put = |pin: u32, high_level: bool| {
                mask |= 1 << pin;
                if high_level {
                    val |= 1 << pin;
                }
            };
            if let Some((cd, wp)) = self.pins.sd_cd_wp {
                put(cd, !self.card);  // low = Karte steckt
                put(wp, false);       // nicht schreibgeschuetzt
            }
            // ATtiny25 IO_IEC = 0 sperrt den IEEE-Bus (petSD+ 2.x)
            let ieee_on = self.panel.as_ref().map(|p| p.io_iec()).unwrap_or(true);
            for (k, b) in self.bus.iter().enumerate() {
                let (mut l, mut d) = (b.ext_pull | b.pub_pull, b.ext_data | b.pub_data);
                if !b.iec && !ieee_on {
                    l = 0;
                    d = 0;
                }
                if !b.iec {
                    // SN75160/75161, DC = high (Geraet), ein TE fuer beide:
                    // ATN, IFC, REN immer empfangen; TE low: EOI, DAV, Daten
                    // empfangen; TE high: NRFD, NDAC empfangen. Bei TE high
                    // und ATN aktiv empfaengt der 75161 auch EOI.
                    let pn = &self.pins;
                    let te = high(out, oe, pn.te);
                    let atn_low = l & ATN != 0;
                    put(pn.atn, l & ATN == 0);
                    put(pn.ifc, l & IFC == 0);
                    if let Some(ren) = pn.ren {
                        put(ren, l & REN == 0);
                    }
                    if !te || atn_low {
                        put(pn.eoi, l & EOI == 0);
                    }
                    if !te {
                        put(pn.dav, l & DAV == 0);
                        for i in 0..8 {
                            put(pn.d_base + i, d & (1 << i) == 0);
                        }
                    } else {
                        put(pn.nrfd, l & NRFD == 0);
                        put(pn.ndac, l & NDAC == 0);
                    }
                } else {
                    // 74LVC14A invertiert: Pin high = Leitung low
                    // SRQ-Bit von simlink ist kein Pegel, sondern der Fast-
                    // Serial-Takt (siehe Bus::fast_in); Leitung sonst frei
                    let i = self.pins.iec_in;
                    put(i[0], l & IEC_CLK != 0);
                    put(i[2], l & IEC_ATN != 0);
                    match fw[k] {
                        Some((srq_low, data_low)) => {
                            put(i[1], l & IEC_DATA != 0 || data_low);
                            put(i[3], srq_low);
                        }
                        None => {
                            put(i[1], l & IEC_DATA != 0);
                            put(i[3], false);
                        }
                    }
                }
            }
        }
        emu.bus.gpio_external_in.store(val as u32, Ordering::Relaxed);
        emu.bus.gpio_external_mask = mask as u32;
        emu.bus.set_gpio_external_in_hi((val >> 32) as u32, (mask >> 32) as u32);
        if self.verbose > 2 {
            eprintln!("psd2sim {:12.5} ms: Bus -> RP {:012x}", t as f64 / 1e9, val);
        }
    }

    /// Bedienfeld nach einem Emulatorschritt bedienen (LCD-Strobe, Tasten)
    fn panel_step(&mut self, emu: &mut Emulator) {
        if let Some(p) = self.panel.as_mut() {
            let (out, oe) = pins_out(emu);
            p.poll(out, oe);
            let ms = emu.cycles() as f64 / emu.bus.sys_clk_hz().max(1) as f64 * 1000.0;
            if ms >= self.next_tick {
                self.next_tick = ms + 1.0;
                p.tick(emu, ms);
            }
        }
    }

    /// Ausgangspins auf die Busse; true, wenn sich etwas geaendert hat
    fn publish(&mut self, emu: &mut Emulator, t: u64) -> bool {
        let (out, oe) = pins_out(emu);
        let mut changed = false;
        // TE schaltet die Richtung der 7516x um: welche Leitungen die
        // Firmware als Eingang sieht, haengt davon ab. Auch ohne Aenderung
        // am Bus muessen die Eingaenge dann neu gesetzt werden, sonst liest
        // die Firmware nach dem Umschalten noch alte Pegel (z. B. NRFD).
        let te_now = high(out, oe, self.pins.te);
        if self.te != Some(te_now) {
            self.te = Some(te_now);
            changed = true;
        }
        let ieee_on = self.panel.as_ref().map(|p| p.io_iec()).unwrap_or(true);
        for b in self.bus.iter_mut() {
            let mut p = 0u8;
            let mut d = 0u8;
            if !b.iec {
                // SN75160/75161: der Controller-Pin wird nur in Senderichtung
                // auf den Bus gegeben; ein offener TTL-Eingang gilt als high
                let pn = &self.pins;
                let te = high(out, oe, pn.te);
                let atn_in = b.ext_pull & ATN != 0;
                if te {
                    if pulled(out, oe, pn.eoi) && !atn_in { p |= EOI; }
                    if pulled(out, oe, pn.dav) { p |= DAV; }
                    for i in 0..8 {
                        if pulled(out, oe, pn.d_base + i) {
                            d |= 1 << i;
                        }
                    }
                } else {
                    if pulled(out, oe, pn.nrfd) { p |= NRFD; }
                    if pulled(out, oe, pn.ndac) { p |= NDAC; }
                }
                if let Some(srq) = self.pins.srq {
                    if pulled(out, oe, srq) { p |= SRQ; }
                }
                if !ieee_on {
                    p = 0;
                    d = 0;
                }
            } else {
                // 74LS07/74LVC07A: Pin low = Leitung low
                let o = self.pins.iec_out;
                // Fast Serial vom RP: fallende SRQ-Flanke beginnt ein Byte,
                // bei jeder steigenden gilt DATA (1 = frei); nach 8 Bits als
                // Byte mit SRQ-Umschaltbit an simlink (wie VICE)
                let srq = pulled(out, oe, o[3]);
                let data = pulled(out, oe, o[1]);
                if srq && !b.fast_srq_prev && !b.fast_out_on {
                    b.fast_out_on = true;
                    b.fast_out_n = 0;
                    b.fast_out_b = 0;
                }
                if !srq && b.fast_srq_prev && b.fast_out_on {
                    b.fast_out_b = (b.fast_out_b << 1) | (!data as u8);
                    b.fast_out_n += 1;
                    if b.fast_out_n == 8 {
                        b.fast_out_on = false;
                        b.pub_fast ^= IEC_SRQ;
                        b.pub_fast_d = b.fast_out_b;
                        if self.verbose > 0 {
                            eprintln!("psd2sim {:12.5} ms: Fast Serial RP -> {:02x}", t as f64 / 1e9, b.fast_out_b);
                        }
                    }
                }
                b.fast_srq_prev = srq;
                if pulled(out, oe, o[0]) { p |= IEC_CLK; }
                if data && !b.fast_out_on { p |= IEC_DATA; }
                if pulled(out, oe, o[2]) { p |= IEC_ATN; }
                p |= b.pub_fast;
                d = b.pub_fast_d;
                if pulled(out, oe, o[4]) { p |= IEC_RESET; }
            }
            if !b.pub_valid || p != b.pub_pull || d != b.pub_data {
                b.pub_valid = true;
                b.pub_pull = p;
                b.pub_data = d;
                unsafe { simlink_set(b.sl, b.slot, t + b.off, p, d) };
                if self.verbose > 1 {
                    eprintln!("psd2sim {:12.5} ms: RP -> {} {:02x}/{:02x}", t as f64 / 1e9,
                              if b.iec { "IEC " } else { "IEEE" }, p, d);
                }
                changed = true;
            }
        }
        changed
    }
}


fn main() {
    let mut args: Vec<String> = std::env::args().skip(1).collect();
    let mut verbose = 0u32;
    let mut look: u64 = 2_000_000;
    let mut sdimg: Option<String> = None;
    let mut board = std::env::var("PSD2_BOARD").unwrap_or_default();
    let mut http: Option<u16> = None;
    let mut hold = String::new();
    let mut psram_mb: Option<usize> = None;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "-v" => { verbose += 1; args.remove(i); }
            "-vv" => { verbose += 2; args.remove(i); }
            "-vvv" => { verbose += 3; args.remove(i); }
            "-s" => {
                sdimg = Some(args[i + 1].clone());
                args.drain(i..i + 2);
            }
            "-b" => {
                board = args[i + 1].clone();
                args.drain(i..i + 2);
            }
            "-w" => {
                http = Some(args[i + 1].parse().expect("-w Port"));
                args.drain(i..i + 2);
            }
            "-r" => {
                // Zeichensatz des LCD: A00 (Vorgabe) oder A02, wie CONFIG_LCD_ROM_A02
                std::env::set_var("PSD2_LCDROM", &args[i + 1]);
                args.drain(i..i + 2);
            }
            "-k" => {
                hold = args[i + 1].clone();
                args.drain(i..i + 2);
            }
            "-l" => {
                look = (args[i + 1].parse::<f64>().expect("-l us") * 1e6) as u64;
                args.drain(i..i + 2);
            }
            "-p" => {
                // PSRAM an QMI-CS1 in MB (2, 4 oder 8), wie Olimex RP2350-PICO2-XXL
                psram_mb = Some(args[i + 1].parse().expect("-p MB"));
                args.drain(i..i + 2);
            }
            _ => i += 1,
        }
    }
    if args.len() != 2 && args.len() != 3 {
        eprintln!("usage: psd2sim [-v] [-l vorausschau_us] [-s sdkarte.img] [-p psram_mb] [-b dip40 [-w port] [-k tasten] [-r A00|A02]] firmware.bin ieeebus [iecbus]");
        std::process::exit(1);
    }
    UART_ALL.store(verbose > 0 || std::env::var("PSD2_UART").is_ok(), Ordering::Relaxed);
    let fw = std::fs::read(&args[0]).expect("Firmware");
    if let Some(p) = &sdimg {
        let c = std::ffi::CString::new(p.clone()).unwrap();
        if unsafe { sd_open(c.as_ptr(), verbose as c_int) } != 0 {
            eprintln!("psd2sim: SD-Abbild {} nicht lesbar", p);
            std::process::exit(1);
        }
        eprintln!("psd2sim: SD-Karte {} ({} Bloecke)", p, unsafe { sd_blocks() });
    }
    let mut uline = String::new();
    // Start wie auf dem Chip ueber den echten Bootrom (A4, in picoem
    // eingebaut); PICOEM_BOOTROM laedt bei Bedarf ein anderes Abbild.
    let bootrom = match std::env::var("PICOEM_BOOTROM") {
        Ok(p) => std::fs::read(p).expect("Bootrom"),
        Err(_) => rp2350_emu::BOOTROM_A4.to_vec(),
    };
    // Schrittweite in Takten: kleiner = Ausgaenge zeitgenauer am Bus
    // Standard: fein (8) nur, solange die Firmware die Interrupts sperrt
    // (AR6-Zeitfenster), sonst grob (64)
    let step: u32 = std::env::var("PSD2_STEP").ok().and_then(|v| v.parse().ok()).unwrap_or(8);
    let pq: u32 = std::env::var("PSD2_PQ").ok().and_then(|v| v.parse().ok()).unwrap_or(64);
    let coarse: u64 = std::env::var("PSD2_COARSE").ok().and_then(|v| v.parse().ok()).unwrap_or(64);
    let mut builder = EmulatorBuilder::new(Config::default())
        .package(Package::Qfn80) // Olimex RP2350-PICO2-XXL: RP2350B
        .step_quantum(step)
        // Timer, UART, SPI, I2C, ADC, PWM, DMA alle n Takte (Kerne, PIO und
        // GPIO weiter je Schritt); PSD2_PQ=0 schaltet das ab
        .peripheral_quantum(pq)
        .semihosting(true);
    if let Some(mb) = psram_mb {
        builder = builder.psram(mb << 20);
        eprintln!("psd2sim: PSRAM {} MB an QMI-CS1", mb);
    }
    let mut emu = builder.build().expect("Emulator");
    trace_init(&mut emu);
    emu.load_bootrom(&bootrom);
    emu.load_flash(&fw);
    emu.reset();
    // Der Bootrom prueft das Abbild (IMAGE_DEF des pico-sdk) und startet es
    // nach etwa 10 ms simulierter Zeit; Kern 1 wartet dort auf
    // multicore_launch.
    let dip40 = board == "dip40" || board == "petsd2_dip40";
    let mut br = Bridge {
        verbose, bus: Vec::new(),
        pins: if dip40 { Pins::dip40() } else { Pins::xxl() },
        panel: None, next_tick: 0.0, card: true, te: None,
    };
    if dip40 {
        let p = panel::new_panel();
        if !hold.is_empty() {
            panel::hold_keys(&p, &hold);
        }
        panel::serve(p.clone(), http.unwrap_or(8488));
        br.panel = Some(panel::PanelLink::attach(&mut emu, p, verbose));
    }
    if std::env::var("PSD2_MMIO").is_ok() {
        emu.bus.mmio_trace_enabled = true;      // MMIO-Zugriffe auf stdout
    }
    if let Ok(ms) = std::env::var("PSD2_SOLO") {
        // ohne Bus: alle Eingaenge frei, nur Firmware und Postfach
        let ms: f64 = ms.parse().unwrap_or(1000.0);
        let mask: u64 = br.pins.ieee_mask();
        let cdwp: u64 = br.pins.sd_cd_wp.map(|(c, w)| (1u64 << c) | (1u64 << w)).unwrap_or(0);
        emu.bus.gpio_external_in.store(mask as u32, Ordering::Relaxed);
        emu.bus.gpio_external_mask = (mask | cdwp) as u32;
        emu.bus.set_gpio_external_in_hi((mask >> 32) as u32, (mask >> 32) as u32);
        let wall = std::time::Instant::now();
        let hz = emu.bus.sys_clk_hz().max(1) as f64;
        let atn_at: f64 = std::env::var("PSD2_SOLO_ATN").ok().and_then(|v| v.parse().ok()).unwrap_or(-1.0);
        let mut atn_done = false;
        let mut rep = 0;
        while (emu.cycles() as f64) / hz * 1000.0 < ms {
            emu.run(64).expect("run");
            mbox(&mut emu, &mut uline);
            br.panel_step(&mut emu);
            let now = (emu.cycles() as f64) / hz * 1000.0;
            if atn_at >= 0.0 && !atn_done && now >= atn_at {
                let v = mask & !(1u64 << br.pins.atn);
                emu.bus.gpio_external_in.store(v as u32, Ordering::Relaxed);
                atn_done = true;
                eprintln!("psd2sim: ATN low bei {:.3} ms", now);
            }
            if atn_done && rep < 20 {
                rep += 1;
                let (out, oe) = pins_out(&emu);
                let p = &emu.bus.pio[0];
                let pp = &emu.core(0).ppb;
                eprintln!("  iser {:08x} {:08x} primask {} basepri {} faultmask {} ipsr {} icsr {:08x}", pp.nvic_iser[0].load(Ordering::Relaxed),
                    pp.nvic_iser[1].load(Ordering::Relaxed), emu.core(0).regs.primask, emu.core(0).regs.basepri, emu.core(0).regs.faultmask, emu.core(0).regs.ipsr(), pp.icsr);
                eprintln!("  {:.4} ms PC {:08x} raw {:05x} inte {:05x} ints {:05x} NRFD_O pulled {} NDAC_O pulled {} in {:012x}",
                    now, emu.core(0).regs.pc(), p.raw_intr_rp2350(), p.int0_inte, p.int0_ints_rp2350(),
                    pulled(out, oe, br.pins.nrfd), pulled(out, oe, br.pins.ndac), emu.gpio_read_all());
            }
        }
        {
            let sp = emu.core(0).regs.sp();
            eprintln!("psd2sim: SP {:08x} gestapelt LR {:08x} PC {:08x} xPSR {:08x}", sp,
                emu.peek(sp + 20), emu.peek(sp + 24), emu.peek(sp + 28));
        }
        if let Ok(list) = std::env::var("PSD2_PEEK") {
            // PSD2_PEEK=20057c94,... : Speicherworte am Ende ausgeben
            for a in list.split(',') {
                if let Ok(a) = u32::from_str_radix(a.trim_start_matches("0x"), 16) {
                    eprintln!("psd2sim: [{:08x}] = {:08x}", a, emu.peek(a & !3));
                }
            }
        }
        eprintln!("psd2sim: {} ms simuliert in {:.1} s, PC {:08x}", ms,
                  wall.elapsed().as_secs_f64(), emu.core(0).regs.pc());
        return;
    }
    if let Ok(n) = std::env::var("PSD2_TRACE") {
        let n: u64 = n.parse().unwrap_or(2000);
        let mut last = 0u32;
        for k in 0..n {
            emu.run(1).expect("run");
            let pc = emu.core(0).regs.pc();
            if pc.wrapping_sub(last) > 8 {
                eprintln!("trace {:6} cyc {:8} pc {:08x}", k, emu.cycles(), pc);
            }
            last = pc;
        }
        return;
    }

    for (k, name) in args[1..].iter().enumerate() {
        let iec = k == 1;
        let kind = if iec { SIMLINK_BUS_IEC } else { SIMLINK_BUS_IEEE };
        let cn = std::ffi::CString::new(name.clone()).unwrap();
        let sl = unsafe {
            let s = simlink_open(cn.as_ptr(), kind, 0, 0xff);
            if s.is_null() { simlink_open(cn.as_ptr(), kind, 1, 0xff) } else { s }
        };
        if sl.is_null() {
            eprintln!("psd2sim: simlink_open {} gescheitert", name);
            std::process::exit(1);
        }
        let slot = unsafe { simlink_attach(sl, SL_TYPE_PICOEM, 0) };
        if slot < 0 {
            eprintln!("psd2sim: kein freier Platz an {}", name);
            std::process::exit(1);
        }
        br.bus.push(Bus {
            sl, slot, iec, off: 0, pub_pull: 0, pub_data: 0, pub_valid: false,
            ext_pull: 0, ext_data: 0, last_ext: 0, warn_peek: 0, pend: Default::default(),
            fast_in: Default::default(), fast_out_on: false, fast_out_n: 0, fast_out_b: 0,
            fast_srq_prev: false, pub_fast: 0, pub_fast_d: 0,
        });
    }
    eprintln!("psd2sim: {} ({} Bytes) an {}", args[0], fw.len(), args[1..].join(" + "));
    let mut waited = 0;
    while br.bus.iter().any(|b| unsafe { simlink_others(b.sl, b.slot) } == 0) {
        std::thread::sleep(std::time::Duration::from_millis(10));
        waited += 1;
        if waited > 3000 {
            eprintln!("psd2sim: nach 30 s keine Gegenseite");
            std::process::exit(1);
        }
    }
    let mut t: u64 = 0;            // Emulatorzeit in ps
    let mut last_cyc = emu.cycles();
    for b in br.bus.iter_mut() {
        b.off = unsafe { simlink_start_time(b.sl, b.slot) };
        b.last_ext = b.off;
        let mut d0 = 0u8;
        b.ext_pull = unsafe { simlink_peek_others(b.sl, b.slot, b.off, &mut d0) };
        b.ext_data = d0;
    }
    br.apply(&mut emu, t);
    br.publish(&mut emu, t);
    for b in &br.bus {
        unsafe { simlink_progress(b.sl, b.slot, b.off + 1) };
    }
    let mut done: u64 = 0;
    let mut next_rep: u64 = 0;
    let wall = std::time::Instant::now();

    'main: loop {
        // wie weit duerfen wir? je Bus: Fortschritt der anderen - 2 (VICE
        // stempelt spaete Aenderungen noch mit done) + Vorausschau
        let mut target = u64::MAX;
        for b in br.bus.iter_mut() {
            let mut err: c_int = 0;
            let mut m = unsafe { simlink_peers_progress(b.sl, b.slot, &mut err) };
            if err != 0 || unsafe { simlink_others(b.sl, b.slot) } == 0 {
                eprintln!("psd2sim: Gegenseite beendet");
                break 'main;
            }
            if m == u64::MAX {
                continue;   // Gegenseite gibt keine Grenze vor
            }
            // Weiter, wenn m - 2 + look ueber done liegt (ohne Ueberlauf
            // gerechnet). Direkt nach dem Anmelden meldet VICE Fortschritt 0
            // oder 1: von dort ist noch nichts endgueltig, die Vorausschau gilt
            // aber schon. Frueher lief m - 2 dabei ueber, last_ext stand danach
            // dauerhaft auf dem Hoechstwert und der PET war nur noch an den
            // Fortschrittsgrenzen sichtbar (Zwischenzustaende fehlten).
            if m + look <= done + b.off + 2 {
                m = unsafe { simlink_wait_peers(b.sl, b.slot, done + b.off + 2 - look) };
                if unsafe { simlink_others(b.sl, b.slot) } == 0 {
                    eprintln!("psd2sim: Gegenseite beendet");
                    break 'main;
                }
                if m == u64::MAX {
                    continue;
                }
            }
            if m < 2 {
                let tg = (m + look - 2).saturating_sub(b.off);
                if tg < target {
                    target = tg;
                }
                continue;
            }
            let upto = m - 2;
            let mut tc: u64 = 0;
            while unsafe { simlink_next_change(b.sl, b.slot, b.last_ext, upto, &mut tc) } != 0 {
                let mut d = 0u8;
                let l = unsafe { simlink_peek_others(b.sl, b.slot, tc, &mut d) };
                b.pend.push_back((tc - b.off + look, l, d));
                b.last_ext = tc;
            }
            {
                let mut d = 0u8;
                let l = unsafe { simlink_peek_others(b.sl, b.slot, upto, &mut d) };
                let (ql, qd) = b.pend.back().map(|e| (e.1, e.2)).unwrap_or((b.ext_pull, b.ext_data));
                if l != ql || d != qd {
                    b.warn_peek += 1;
                    if b.warn_peek <= 10 || b.warn_peek % 1000 == 0 {
                        eprintln!("psd2sim: WARNUNG ({}) Zustand an der Grenze {:.6} ms nur nachtraeglich gesehen ({:02x}/{:02x}, zuletzt {:02x}/{:02x})",
                                  b.warn_peek, upto as f64 / 1e9, l, d, ql, qd);
                    }
                    b.pend.push_back((upto - b.off + look, l, d));
                }
                if upto > b.last_ext {
                    b.last_ext = upto;
                }
            }
            let tg = (upto + look).saturating_sub(b.off);
            if tg < target {
                target = tg;
            }
        }
        if target == u64::MAX || target <= t {
            std::thread::sleep(std::time::Duration::from_micros(200));
            continue;
        }
        while t < target {
            let mut chg = false;
            for b in br.bus.iter_mut() {
                while let Some(&(at, l, d)) = b.pend.front() {
                    if at > t {
                        break;
                    }
                    b.pend.pop_front();
                    if b.iec && (l ^ b.ext_pull) & IEC_SRQ != 0 {
                        // Fast-Serial-Byte vom Laufwerk: als 8 SRQ-Takte ausgeben
                        let st = b.fast_in.back().map(|e| e.0 + 8 * FS_BIT_PS).unwrap_or(0).max(at);
                        b.fast_in.push_back((st, d));
                        if verbose > 0 {
                            eprintln!("psd2sim {:12.5} ms: Fast Serial Laufwerk -> {:02x}", at as f64 / 1e9, d);
                        }
                    }
                    if l != b.ext_pull || d != b.ext_data {
                        b.ext_pull = l;
                        b.ext_data = d;
                        chg = true;
                    }
                }
            }
            if chg || br.bus.iter().any(|b| !b.fast_in.is_empty()) {
                br.apply(&mut emu, t);
            }
            let n = if emu.core(0).regs.primask != 0 { step as u64 } else { coarse };
            emu.run(n).expect("run");
            mbox(&mut emu, &mut uline);
            br.panel_step(&mut emu);
            // Schreibpuffer leeren, gezogenen Stick erkennen (Kartenschalter)
            let card = unsafe { sd_present() } != 0;
            if card != br.card {
                br.card = card;
                br.apply(&mut emu, t);
            }
            let c = emu.cycles();
            let hz = emu.bus.sys_clk_hz().max(1) as u64;
            t += (c - last_cyc) * 1_000_000_000_000 / hz;
            last_cyc = c;
            if br.publish(&mut emu, t) {
                // eigene Ausgaenge wirken sofort auf die eigenen Eingaenge
                br.apply(&mut emu, t);
            }
        }
        done = t;
        for b in &br.bus {
            unsafe { simlink_progress(b.sl, b.slot, done + b.off + 1) };
        }
        if verbose > 0 && t >= next_rep {
            eprintln!(
                "psd2sim {:10.3} ms (Echtzeit {:.1} s): PC {:08x}, in {:012x}",
                t as f64 / 1e9, wall.elapsed().as_secs_f64(), emu.core(0).regs.pc(), emu.gpio_read_all()
            );
            next_rep = t + 250_000_000_000;
        }
    }
    for b in &br.bus {
        unsafe {
            simlink_detach(b.sl, b.slot);
            simlink_close(b.sl, 0);
        }
    }
    unsafe { sd_close() };      // Schreibpuffer leeren
}
