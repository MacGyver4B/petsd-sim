/*
 * psdnode.h - petSD+ (NODISKEMU auf ATmega1284P in simavr) als Knoten
 *
 * Version 1.1 (5.12.2026): Rueckruf display_cursor (Anzeige mit Cursor).
 * Version 1.0 (5.12.2026), freigegeben von der Hauptunterhaltung
 * (docufolder petsd-sim/geraete-schnittstelle.md). Benutzer: petsdsim
 * (Kommandozeile, simlink) und psd2sim als gemeinsamer Gerätehost.
 *
 * Grundsätze
 * - Ein Knoten = ein psdnode_t. Kein globaler Zustand: mehrere Knoten im
 *   selben Prozess sind erlaubt, jeder mit eigenem avr_t, eigener Karte und
 *   eigenem Bedienfeld.
 * - Zeit überall in Pikosekunden (uint64_t) auf der Zeitachse des Hosts.
 *   Der Knoten rechnet seine Takte selbst um (16 MHz, per CLKPR 8 MHz für
 *   IEC).
 * - Der Host treibt die Zeit: psdnode_run_until(). Rückrufe kommen nur aus
 *   psdnode_new, psdnode_run_until, psdnode_reset und psdnode_free.
 * - Alle Rückrufe tragen den Zeitstempel der Änderung und den Host-Kontext
 *   (cb.ctx). Ein Rückruf darf den Knoten nicht wieder aufrufen (außer
 *   psdnode_now und psdnode_get_state).
 * - Nicht threadsicher; ein Knoten gehört zu einem Thread. Verschiedene
 *   Knoten dürfen in verschiedenen Threads laufen.
 * - Strings sind UTF-8, nullterminiert, nur während des Rückrufs gültig.
 *
 * Linken: libpsdnode.a + libsimavr.a (Fork MacGyver4B/simavr) + libelf.
 * Das Bedienfeld-Modell steckt in psdpanel (Rust): aus C libpsdpanel.a
 * dazulinken; ein Rust-Host nimmt stattdessen die Kiste psdpanel als
 * Abhängigkeit (sie exportiert dieselben C-Symbole).
 */
#ifndef PSDNODE_H
#define PSDNODE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------- Version */

/* Hauptversion wechselt bei inkompatibler Änderung, Nebenversion bei
   Erweiterung (neue Felder am Ende der Strukturen, neue Funktionen). */
#define PSDNODE_VERSION_MAJOR 1
#define PSDNODE_VERSION_MINOR 1

/* (major << 16) | minor der gelinkten Bibliothek. Der Host prüft major. */
uint32_t psdnode_version(void);

/* Kurztext für Logs, z. B. "psdnode 1.1 (simavr 9cbe353)" */
const char *psdnode_version_string(void);

/* ------------------------------------------------------------ Bus (IEEE) */

/* Leitungen wie simlink (SL_IEEE_*): gesetztes Bit = Leitung auf low
   gezogen. Daten D1–D8 ebenso als Bitmaske (Bit 0 = D1), gesetzt = low. */
#define PSDNODE_IEEE_ATN   0x01
#define PSDNODE_IEEE_DAV   0x02
#define PSDNODE_IEEE_NRFD  0x04
#define PSDNODE_IEEE_NDAC  0x08
#define PSDNODE_IEEE_EOI   0x10
#define PSDNODE_IEEE_SRQ   0x20
#define PSDNODE_IEEE_IFC   0x40
#define PSDNODE_IEEE_REN   0x80

/* --------------------------------------------------------------- Konsole */

/* Firmware-Log und Statusmeldungen schreibt die Firmware zeichenweise in
   ein Konsolenregister (simavr-Konsole). Adresse:
   - aus dem ELF, wenn die Firmware AVR_MCU_SIMAVR_CONSOLE(reg) angibt
     (Sektion .mmcu, kommt nicht ins Flash), sonst
   - PSDNODE_CONSOLE_ADDR (Datenadresse 0xFF, beim ATmega1284P reserviert;
     NODISKEMU schreibt dort ohne die Konsolen-Option nicht).
   Zeilen enden mit '\n' ('\r' wird ignoriert, Zeilen über 255 Zeichen
   werden geteilt). Eine Zeile, die mit '!' beginnt, ist eine
   Statusmeldung, sonst Firmware-Log:
     !image <name>          Abbild eingebunden (<name> wie im Verzeichnis)
     !image -               kein Abbild (FAT-Verzeichnis)
     !drive <n> <text>      frei für spätere Meldungen je Laufwerk
   Der Knoten reicht sie ohne das '!' als PSDNODE_LOG_STATUS weiter; das
   Format des Statuslogs (@<takt> <gerät>:<laufwerk> ...) baut der Host. */
#define PSDNODE_CONSOLE_ADDR 0x00FF

/* -------------------------------------------------------------- Rückrufe */

typedef enum {
    PSDNODE_LOG_CONSOLE = 0,   /* Firmware-Log über die Konsole */
    PSDNODE_LOG_STATUS  = 1,   /* Konsolenzeile mit '!', ohne das '!' */
    PSDNODE_LOG_UART    = 2,   /* UART0 (Debugausgabe, falls eingebaut) */
    PSDNODE_LOG_DIAG    = 3,   /* Meldungen des Knotens selbst (Warnung,
                                  Hänger, AVR angehalten, EEPROM ...) */
} psdnode_log_kind_t;

/* Messpunkte für VCD bzw. Statuslog; Wert 0/1 */
typedef enum {
    PSDNODE_PROBE_TE        = 0,   /* 75160/75161 senden (PC3) */
    PSDNODE_PROBE_SD_SS     = 1,   /* SD-Karte: 1 = nicht ausgewählt (PB4) */
    PSDNODE_PROBE_ATN_ISR   = 2,   /* ATN-Interrupt (INT0) läuft */
    PSDNODE_PROBE_LED_BUSY  = 3,   /* grüne LED (PD1) */
    PSDNODE_PROBE_LED_DIRTY = 4,   /* rote LED (PD0) */
    PSDNODE_PROBE_COUNT
} psdnode_probe_t;

/* Cursor des LCD (HD44780). row/col 0-basiert; -1, wenn die Adresse
   außerhalb der sichtbaren 20x4 liegt (oder im CGRAM). line = Cursor als
   Unterstrich an (Display-Control C), blink = Blinkblock an (B); beide
   unabhängig, der Cursor ist zu sehen, wenn eines davon gesetzt ist.
   Seit 1.1. */
typedef struct {
    int row, col;
    int line, blink;
} psdnode_cursor_t;

typedef struct {
    void *ctx;   /* Host-Kontext, wird jedem Rückruf mitgegeben */

    /* Ausgänge des Knotens auf den Bus (nach dem Modell der 75160/75161),
       nur bei Änderung, außerdem einmal in psdnode_new. Pflicht. */
    void (*bus_out)(void *ctx, uint64_t t_ps, uint8_t lines, uint8_t data);

    /* Logzeilen (ohne '\n'). Pflicht. */
    void (*log)(void *ctx, uint64_t t_ps, psdnode_log_kind_t kind, const char *text);

    /* Messpunkte, nur bei Änderung. Darf NULL sein. */
    void (*probe)(void *ctx, uint64_t t_ps, psdnode_probe_t id, int value);

    /* Anzeige des eingebauten Bedienfelds (LCD 20x4), nur bei Änderung,
       geprüft je simulierter Millisekunde: vier Zeilen zu 20 Zeichen,
       getrennt durch '\n', Sonderzeichen als Unicode. Darf NULL sein. */
    void (*display)(void *ctx, uint64_t t_ps, const char *lines);

    /* Wahlweise statt des eingebauten Bedienfelds (panel = 0): Pins von
       LCD (4 Bit) und I2C-Slave (ATtiny25, DS3231) an den Host. Alle
       dürfen NULL sein; ohne i2c_start antwortet am I2C niemand. */
    void (*lcd)(void *ctx, uint64_t t_ps, int e, int rs, uint8_t nibble);
    int  (*i2c_start)(void *ctx, uint64_t t_ps, uint8_t addr7, int read); /* 1 = ACK */
    int  (*i2c_write)(void *ctx, uint64_t t_ps, uint8_t byte);            /* 1 = ACK */
    uint8_t (*i2c_read)(void *ctx, uint64_t t_ps);
    void (*i2c_stop)(void *ctx, uint64_t t_ps);

    /* Seit 1.1: Anzeige mit Cursor, bei jeder Änderung von Text oder
       Cursor (Position, line, blink), geprüft je simulierter Millisekunde.
       Ist er gesetzt, wird display nicht mehr gerufen. Darf NULL sein. */
    void (*display_cursor)(void *ctx, uint64_t t_ps, const char *lines,
                           const psdnode_cursor_t *cursor);
} psdnode_callbacks_t;

/* ---------------------------------------------------------- Konfiguration */

/* Neue Felder kommen nur am Ende dazu (cb ist das letzte Feld der
   Konfiguration, neue Rückrufe stehen am Ende von psdnode_callbacks_t).
   Ein Host, der mit einer älteren psdnode.h übersetzt ist, trägt die
   kleinere size ein; fehlende Felder gelten dann als 0/NULL. */
typedef struct {
    uint32_t size;            /* = sizeof(psdnode_config_t), für spätere Erweiterung */
    const char *firmware;     /* ELF (Flash, .eeprom, .mmcu) */
    const char *card;         /* SD-Abbild oder Laufwerk (blkdev) */
    const char *eeprom;       /* EEPROM-Datei (4 KB); NULL = Inhalt aus dem
                                 ELF, nichts speichern */
    uint64_t start_ps;        /* Zeit des Knotens beim Anlegen */
    int card_present;         /* 1 = Karte steckt */
    int write_protect;        /* 1 = Schreibschutz */
    int verbose;              /* 0..3, mehr PSDNODE_LOG_DIAG */

    /* Bedienfeld */
    int panel;                /* 1 = eingebautes Bedienfeld (psdpanel):
                                 LCD, Tasten, ATtiny25, DS3231; 0 = keins
                                 bzw. die Pin-Rückrufe */
    int64_t rtc_epoch;        /* DS3231 ab diesem Zeitpunkt (Unix-Sekunden,
                                 als Ortszeit) in simulierter Zeit;
                                 0 = Uhr des Rechners */
    uint16_t web_port;        /* Webseite des Bedienfelds, 0 = keine */
    const char *keys_hold;    /* Tasten ab Start ("PREV", "NEXT+SEL") oder NULL */

    psdnode_callbacks_t cb;
} psdnode_config_t;

typedef struct psdnode psdnode_t;

/* Legt einen Knoten an (Reset-Zustand, Zeit = start_ps). Bei Fehler NULL
   und Text in err (falls err != NULL). */
psdnode_t *psdnode_new(const psdnode_config_t *cfg, char *err, size_t errlen);

/* Speichert das EEPROM (falls Datei), schließt die Karte, gibt alles frei. */
void psdnode_free(psdnode_t *n);

/* Reset zur Zeit t_ps (Reset-Taster): AVR zurück auf den Anfang, Takt
   wieder 16 MHz, EEPROM, Karte und Bedienfeld bleiben. t_ps < now: zur
   Zeit now. Danach gelten die Busausgänge des frisch gestarteten AVR
   (bus_out, falls sie sich ändern). */
void psdnode_reset(psdnode_t *n, uint64_t t_ps);

/* ------------------------------------------------------------------ Lauf */

typedef enum {
    PSDNODE_OK      = 0,   /* Zeit erreicht */
    PSDNODE_OUTPUT  = 1,   /* früher zurück: Busausgang geändert (Flag) */
    PSDNODE_HALTED  = 2,   /* AVR angehalten (cpu_Done) */
    PSDNODE_CRASHED = 3,   /* AVR abgestürzt (cpu_Crashed), Details im Log */
} psdnode_status_t;

/* Flags für psdnode_run_until */
#define PSDNODE_STOP_ON_OUTPUT 0x01   /* nach einem bus_out zurückkehren */

/* Rechnet bis mindestens t_ps. Der AVR führt nur ganze Befehle aus, die
   erreichte Zeit kann daher bis zu einem Befehl (≤ 0,25 µs bei 16 MHz,
   ≤ 0,5 µs bei 8 MHz) über t_ps liegen; sie steht in *now_ps (darf NULL
   sein). Mit PSDNODE_STOP_ON_OUTPUT kehrt der Knoten nach dem Befehl
   zurück, der den Busausgang geändert hat (Rückgabe PSDNODE_OUTPUT).
   t_ps <= now tut nichts. */
psdnode_status_t psdnode_run_until(psdnode_t *n, uint64_t t_ps, unsigned flags,
                                   uint64_t *now_ps);

/* Aktuelle Zeit des Knotens. */
uint64_t psdnode_now(const psdnode_t *n);

/* ---------------------------------------------------------------- Eingänge */

/* Buszustand der anderen (ohne den eigenen Ausgang), wirksam ab t_ps.
   Aufrufe in zeitlicher Reihenfolge. Der Knoten reiht sie ein und legt
   sie während run_until zum richtigen Zeitpunkt an die Pins (über das
   Modell der 75160/75161). t_ps < now ist erlaubt (Zeitquantum des Hosts):
   der Zustand gilt dann sofort; bei verbose >= 2 meldet der Knoten die
   Verspätung (now - t_ps) als PSDNODE_LOG_DIAG. */
void psdnode_bus_in(psdnode_t *n, uint64_t t_ps, uint8_t lines, uint8_t data);

/* Sofort wirksam (zur Zeit psdnode_now):
   Tasten als Spannung an ADC7 in mV; 0 = wieder das Bedienfeld bzw. der
   Ruhewert (2690 mV, keine Taste). */
void psdnode_set_keys(psdnode_t *n, uint32_t mv);
void psdnode_set_card(psdnode_t *n, int present, int write_protect);

/* ---------------------------------------------------------------- Diagnose */

typedef struct {
    uint32_t size;            /* = sizeof(psdnode_state_t) */
    uint32_t pc;              /* Byteadresse */
    uint16_t sp, min_sp;      /* aktuell, tiefster seit Start */
    uint64_t cycles;          /* AVR-Takte seit dem Anlegen */
    uint32_t hz;              /* aktueller Takt (16 MHz / 8 MHz) */
    uint8_t  bus_lines, bus_data;      /* eigener Ausgang */
    uint8_t  ext_lines, ext_data;      /* zuletzt angelegter Eingang */
} psdnode_state_t;

void psdnode_get_state(const psdnode_t *n, psdnode_state_t *st);

/* EEPROM jetzt schreiben (sonst je simulierte Sekunde bei Änderung und in
   psdnode_free). 0 = ok. */
int psdnode_flush(psdnode_t *n);

#ifdef __cplusplus
}
#endif

#endif /* PSDNODE_H */
