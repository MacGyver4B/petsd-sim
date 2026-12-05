/*
 * psdnode.c - petSD+ (NODISKEMU, ATmega1284P in simavr) als Knoten,
 * Schnittstelle in psdnode.h
 *
 * Herausgeloest aus petsdsim.c (5.12.2026): gleiches Verhalten, aber der
 * ganze Zustand steht in struct psdnode, Bus, Log und Messpunkte gehen
 * ueber Rueckrufe an den Host.
 *
 * Pinbelegung (NODISKEMU src/avr/arch-config.h, HW_PETSDPLUS):
 *   PA0-6, PD7  D1-D8       PC3 TE (1 = senden)
 *   PC7 NRFD   PC6 NDAC   PC5 DAV   PC4 EOI   PC2 IFC   PD2 ATN (INT0)
 *   PB4 SS, PB5 MOSI, PB6 MISO, PB7 SCK (SD)   PD5 Karte da (low)
 *   PD6 Schreibschutz (high = geschuetzt)   PA7/ADC7 Tasten
 *   LCD: PB0-3 DB4-DB7, PD3 RS, PD4 E
 *   I2C (softi2c): SCL PC0, SDA PC1; ATtiny25 0x26, DS3231 0x68
 *   LEDs: PD1 BUSY (gruen), PD0 DIRTY (rot), aktiv high
 */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sim_avr.h"
#include "sim_elf.h"
#include "sim_io.h"
#include "sim_irq.h"
#include "avr_ioport.h"
#include "avr_spi.h"
#include "avr_adc.h"
#include "avr_eeprom.h"
#include "avr_uart.h"

#include "psdnode.h"
#include "../blkdev.h"

#ifndef PSDNODE_SIMAVR
#define PSDNODE_SIMAVR "?"
#endif

/* Bedienfeld (psdpanel, Rust): Objekt-Schnittstelle */
typedef struct PanelObj PanelObj;
PanelObj *psdpanel_new(uint16_t port, const char *hold, uint32_t verbose, int64_t rtc_epoch);
void     psdpanel_free(PanelObj *o);
void     psdpanel_obj_lcd_pins(PanelObj *o, uint8_t e, uint8_t rs, uint8_t nib);
void     psdpanel_obj_leds(PanelObj *o, uint8_t l);
uint8_t  psdpanel_obj_i2c_start(PanelObj *o, uint8_t addr, uint8_t read);
uint8_t  psdpanel_obj_i2c_write(PanelObj *o, uint8_t byte);
uint8_t  psdpanel_obj_i2c_read(PanelObj *o);
void     psdpanel_obj_i2c_stop(PanelObj *o);
uint8_t  psdpanel_obj_tick(PanelObj *o, double sim_ms);
size_t   psdpanel_obj_text(PanelObj *o, char *buf, size_t len);
void     psdpanel_obj_cursor(PanelObj *o, int32_t *row, int32_t *col, int32_t *line, int32_t *blink);
uint32_t psdpanel_key_mv(uint8_t keys);

/* Datenadressen der Ports (I/O + 0x20) */
#define A_PINA  0x20
#define A_DDRA  0x21
#define A_PORTA 0x22
#define A_PORTB 0x25
#define A_PINC  0x26
#define A_DDRC  0x27
#define A_PORTC 0x28
#define A_PIND  0x29
#define A_DDRD  0x2a
#define A_PORTD 0x2b

#define F_XTAL 16000000ULL
#define EE_SIZE 4096
#define KEYS_IDLE_MV 2690       /* Ruhewert der Tastenleiter (ADC etwa 550) */
#define HIST 24

enum { SD_CMD, SD_WRWAIT, SD_WRDATA, SD_MWRWAIT, SD_MWRDATA, SD_RDMULTI };
enum { I2C_IDLE, I2C_RX, I2C_RXACK, I2C_TX, I2C_TXACK };

typedef struct { uint64_t t; uint8_t l, d; } bus_ev_t;
typedef struct { struct psdnode *n; int i; } port_ref_t;

struct psdnode {
    psdnode_callbacks_t cb;
    int verbose;
    avr_t *avr;
    char *ee_path;

    /* Zeit: Takt stueckweise (CLKPR), Reset setzt avr->cycle auf 0 */
    uint64_t start_ps, clk_ps, clk_cyc, ps_cycle, cyc_base;
    uint32_t cur_hz;
    unsigned min_sp;
    int halted;

    /* EEPROM-Datei */
    uint8_t ee_saved[EE_SIZE];
    uint64_t ee_next;

    /* von aussen getriebene Pins */
    uint8_t ext_mask[4], ext_val[4];

    /* Bus */
    uint8_t pub_pull, pub_data, ext_pull, ext_data;
    int pub_te, pub_valid, ext_valid, out_changed;
    bus_ev_t *q;
    size_t q_head, q_n, q_cap;

    /* Messpunkte */
    int probe_val[PSDNODE_PROBE_COUNT];
    int isr_on;
    unsigned isr_sp;
    uint64_t hang_since;
    int hang_told;

    /* Karte */
    blkdev_t *blk;
    uint64_t img_blocks;
    int card_present, write_protect, card_was;
    uint8_t cmd[6];
    int cmdlen, acmd;
    uint8_t out[1200];
    int outlen, outpos, sdst;
    uint8_t wbuf[514];
    int wpos;
    uint32_t waddr, raddr;
    int sd_ss, idle;
    unsigned long spi_n;
    struct { unsigned long n; uint8_t c, st; uint32_t arg; } hist[HIST];
    unsigned hist_pos, reinits;
    int started;

    /* Bedienfeld */
    PanelObj *panel;
    int i2c_on;
    uint64_t panel_next;
    uint8_t panel_keys;
    uint32_t host_mv, adc_mv;
    char disp[512];
    psdnode_cursor_t cur;
    int disp_valid;
    int i2c_st, i2c_nbit, i2c_addr_phase, i2c_after_addr, i2c_rw, i2c_sel, i2c_ack, i2c_nack;
    uint8_t i2c_sh, i2c_tx;
    int i2c_low, i2c_low_pub, i2c_pscl, i2c_psda;

    /* Zeilen von UART und Konsole */
    char uart_line[256], con_line[256];
    int uart_n, con_n;

    port_ref_t refs[3];     /* Parameter fuer pin_read (Ports A, C, D) */
};

/* ------------------------------------------------------------- Hilfen */

uint32_t psdnode_version(void)
{
    return ((uint32_t)PSDNODE_VERSION_MAJOR << 16) | PSDNODE_VERSION_MINOR;
}

const char *psdnode_version_string(void)
{
    return "psdnode 1.1 (simavr " PSDNODE_SIMAVR ")";
}

static uint64_t sim_ps(const psdnode_t *n)
{
    return n->clk_ps + (n->avr->cycle - n->clk_cyc) * n->ps_cycle;
}

uint64_t psdnode_now(const psdnode_t *n)
{
    return n->start_ps + sim_ps(n);
}

static void nlog(psdnode_t *n, psdnode_log_kind_t kind, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    n->cb.log(n->cb.ctx, psdnode_now(n), kind, buf);
}

static void probe(psdnode_t *n, psdnode_probe_t id, int v)
{
    v = v ? 1 : 0;
    if (n->probe_val[id] != v) {
        n->probe_val[id] = v;
        if (n->cb.probe) n->cb.probe(n->cb.ctx, psdnode_now(n), id, v);
    }
}

/* Takt: Der petSD+ hat einen 16-MHz-Quarz, die Fuses (LFUSE 0xF7, CKDIV8
   aus) lassen ihn ab Reset ungeteilt laufen. Die Firmware teilt per CLKPR
   nur fuer IEC auf 8 MHz (bus.h, IEC_SLOW_IEEE_FAST). simavr bildet CLKPR
   nicht nach; daher hier mitfuehren und die Zeit stueckweise aufsummieren. */
static void clkpr_write(struct avr_t *a, avr_io_addr_t addr, uint8_t v, void *param)
{
    psdnode_t *n = param;
    a->data[addr] = v;
    if (v & 0x80) {
        return;                         /* CLKPCE, Wert folgt */
    }
    n->clk_ps = sim_ps(n);
    n->clk_cyc = a->cycle;
    n->cur_hz = (uint32_t)(F_XTAL >> (v & 0x0f));
    n->ps_cycle = 1000000000000ULL / n->cur_hz;
    a->frequency = n->cur_hz;
    if (n->verbose) nlog(n, PSDNODE_LOG_DIAG, "CLKPR %02x -> %u Hz", v, n->cur_hz);
}

/* ---------------------------------------------------------- EEPROM-Datei */

static void ee_load(psdnode_t *n)
{
    uint8_t buf[EE_SIZE];
    avr_eeprom_desc_t d;
    FILE *f;
    d.ee = n->ee_saved; d.offset = 0; d.size = EE_SIZE;
    avr_ioctl(n->avr, AVR_IOCTL_EEPROM_GET, &d);    /* Stand aus dem ELF */
    if (!n->ee_path || !(f = fopen(n->ee_path, "rb"))) {
        return;
    }
    if (fread(buf, 1, EE_SIZE, f) == EE_SIZE) {
        d.ee = buf;
        avr_ioctl(n->avr, AVR_IOCTL_EEPROM_SET, &d);
        memcpy(n->ee_saved, buf, EE_SIZE);
        nlog(n, PSDNODE_LOG_DIAG, "EEPROM aus %s", n->ee_path);
    }
    fclose(f);
}

int psdnode_flush(psdnode_t *n)
{
    uint8_t buf[EE_SIZE];
    avr_eeprom_desc_t d;
    FILE *f;
    if (!n->ee_path) {
        return 0;
    }
    d.ee = buf; d.offset = 0; d.size = EE_SIZE;
    avr_ioctl(n->avr, AVR_IOCTL_EEPROM_GET, &d);
    if (!memcmp(buf, n->ee_saved, EE_SIZE)) {
        return 0;
    }
    if (!(f = fopen(n->ee_path, "wb")) || fwrite(buf, 1, EE_SIZE, f) != EE_SIZE) {
        if (f) fclose(f);
        nlog(n, PSDNODE_LOG_DIAG, "EEPROM nach %s nicht geschrieben", n->ee_path);
        return -1;
    }
    fclose(f);
    memcpy(n->ee_saved, buf, EE_SIZE);
    if (n->verbose) nlog(n, PSDNODE_LOG_DIAG, "EEPROM nach %s", n->ee_path);
    return 0;
}

/* jede simulierte Sekunde */
static void ee_poll(psdnode_t *n)
{
    if (sim_ps(n) >= n->ee_next) {
        n->ee_next = sim_ps(n) + 1000000000000ULL;
        psdnode_flush(n);
    }
}

/* ------------------------------------------------------- Pins von aussen */

/* Eingang von aussen treiben. Als "extern" markiert, damit ein Pull-up der
   Firmware den Pegel nicht ueberschreibt (simavr nimmt sonst den Pull-up). */
static void pin(psdnode_t *n, char port, int bit, int v)
{
    avr_ioport_external_t e;
    int i = port - 'A';
    n->ext_mask[i] |= (uint8_t)(1 << bit);
    if (v) {
        n->ext_val[i] |= (uint8_t)(1 << bit);
    } else {
        n->ext_val[i] &= (uint8_t)~(1 << bit);
    }
    e.name = (unsigned long)port;
    e.mask = n->ext_mask[i];
    e.value = n->ext_val[i];
    avr_ioctl(n->avr, AVR_IOCTL_IOPORT_SET_EXTERNAL(port), &e);
    avr_raise_irq(avr_io_getirq(n->avr, AVR_IOCTL_IOPORT_GETIRQ(port), bit), v ? 1 : 0);
}

/* simavr (ab 1.7) schreibt beim Ausgeben den PORT-Wert ins PIN-Register.
   Schaltet die Firmware den Pin danach auf Eingang, bleibt dort der alte
   Ausgangspegel stehen: der externe Pegel wird nicht neu eingetragen, weil
   sich der Wert der IRQ-Leitung nicht aendert (gefilterter IRQ). Beim
   Lesen von PINx die extern getriebenen Eingaenge daher selbst eintragen.
   simavr ruft diesen Hook bei jedem Lesen auf und liefert danach PINx. */
static void pin_read(struct avr_irq_t *irq, uint32_t value, void *param)
{
    port_ref_t *r = param;
    psdnode_t *n = r->n;
    int i = r->i;
    static const uint8_t pin_addr[4] = { A_PINA, 0, A_PINC, A_PIND };
    static const uint8_t ddr_addr[4] = { A_DDRA, 0, A_DDRC, A_DDRD };
    uint8_t m = n->ext_mask[i] & (uint8_t)~n->avr->data[ddr_addr[i]];
    (void)irq;
    n->avr->data[pin_addr[i]] = (uint8_t)((value & ~m) | (n->ext_val[i] & m));
}

/* nach avr_reset (loescht die I/O-Register): externe Pegel neu anlegen */
static void pins_reapply(psdnode_t *n)
{
    int i, b;
    for (i = 0; i < 4; i++) {
        uint8_t m = n->ext_mask[i];
        for (b = 0; b < 8; b++) {
            if (m & (1 << b)) pin(n, (char)('A' + i), b, (n->ext_val[i] >> b) & 1);
        }
    }
}

static void set_adc(psdnode_t *n)
{
    uint32_t mv = n->host_mv ? n->host_mv
                : n->panel ? psdpanel_key_mv(n->panel_keys) : KEYS_IDLE_MV;
    n->adc_mv = mv;
    avr_raise_irq(avr_io_getirq(n->avr, AVR_IOCTL_ADC_GETIRQ, ADC_IRQ_ADC7), mv);
}

/* ------------------------------------------------------------- SD-Karte */

static int card_ok(psdnode_t *n)
{
    return n->card_present && n->blk && blkdev_present(n->blk);
}

static const char *stname[] = { "CMD", "WRWAIT", "WRDATA", "MWRWAIT", "MWRDATA", "RDMULTI" };

/* Diagnose: die letzten SD-Befehle; faengt die Firmware die Karte mitten im
   Betrieb neu an (CMD0), werden sie ausgegeben */
static void sd_diag(psdnode_t *n, const char *why, int st, int wp)
{
    unsigned i;
    n->reinits++;
    if (n->reinits > 20 && n->reinits % 100) return;
    nlog(n, PSDNODE_LOG_DIAG, "SD-Diagnose (%u): %s (Zustand %s, Schreibpos %d, SPI-Byte %lu). Letzte Befehle:",
         n->reinits, why, stname[st], wp, n->spi_n);
    for (i = 0; i < HIST; i++) {
        unsigned k = (n->hist_pos + i) % HIST;
        if (!n->hist[k].n) continue;
        nlog(n, PSDNODE_LOG_DIAG, "  @%lu %s CMD%u %08x", n->hist[k].n, stname[n->hist[k].st],
             n->hist[k].c, n->hist[k].arg);
    }
}

static uint16_t crc16(const uint8_t *p, int len)
{
    uint16_t c = 0;
    int i, k;
    for (i = 0; i < len; i++) {
        c ^= (uint16_t)p[i] << 8;
        for (k = 0; k < 8; k++) {
            c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
        }
    }
    return c;
}

static void q(psdnode_t *n, uint8_t b) { if (n->outlen < (int)sizeof n->out) n->out[n->outlen++] = b; }

static void q_block(psdnode_t *n, uint32_t blk)
{
    uint8_t d[512];
    uint16_t c;
    memset(d, 0, sizeof d);
    if (blk < n->img_blocks) {
        if (blkdev_read(n->blk, blk, d)) {
            memset(d, 0, sizeof d);
        }
    }
    c = crc16(d, 512);
    q(n, 0xff); q(n, 0xfe);
    if (n->outlen + 514 > (int)sizeof n->out) {
        return;
    }
    memcpy(n->out + n->outlen, d, 512);
    n->outlen += 512;
    q(n, (uint8_t)(c >> 8)); q(n, (uint8_t)c);
}

static void sd_command(psdnode_t *n)
{
    int c = n->cmd[0] & 0x3f;
    uint32_t arg = ((uint32_t)n->cmd[1] << 24) | ((uint32_t)n->cmd[2] << 16) |
                   ((uint32_t)n->cmd[3] << 8) | n->cmd[4];
    uint8_t r1 = n->idle ? 0x01 : 0x00;
    n->outlen = n->outpos = 0;
    n->hist[n->hist_pos].n = n->spi_n; n->hist[n->hist_pos].c = (uint8_t)(c | (n->acmd ? 0x80 : 0));
    n->hist[n->hist_pos].st = (uint8_t)n->sdst; n->hist[n->hist_pos].arg = arg;
    n->hist_pos = (n->hist_pos + 1) % HIST;
    if (c == 0 && !n->acmd && n->started >= 200) sd_diag(n, "Firmware setzt die Karte zurueck", n->sdst, n->wpos);
    if (!n->acmd && (c == 17 || c == 18 || c == 24 || c == 25) && n->started < 200) n->started++;
    q(n, 0xff);                 /* Ncr */
    if (n->verbose > 2) nlog(n, PSDNODE_LOG_DIAG, "SD %sCMD%d %08x", n->acmd ? "A" : "", c, arg);
    if (n->acmd) {
        n->acmd = 0;
        if (c == 41) {
            n->idle = 0;
            q(n, 0x00);
        } else {
            q(n, r1);
        }
        return;
    }
    switch (c) {
    case 0:  n->idle = 1; q(n, 0x01); break;
    case 1:  n->idle = 0; q(n, 0x00); break;    /* MMC-Init, SD ignoriert */
    case 8:  q(n, 0x01); q(n, 0); q(n, 0); q(n, 0x01); q(n, n->cmd[4]); break;
    case 55: q(n, r1); n->acmd = 1; break;
    case 58: q(n, r1); q(n, 0xc0); q(n, 0xff); q(n, 0x80); q(n, 0x00); break;   /* CCS = 1 */
    case 59: case 16: q(n, r1); break;
    case 9: {                   /* CSD v2 */
        uint8_t csd[16] = { 0x40, 0x0e, 0x00, 0x32, 0x5b, 0x59, 0x00, 0, 0, 0,
                            0x7f, 0x80, 0x0a, 0x40, 0x00, 0x01 };
        uint32_t cs = (uint32_t)(n->img_blocks / 1024) - 1;
        uint16_t cc;
        csd[7] = (uint8_t)((cs >> 16) & 0x3f);
        csd[8] = (uint8_t)(cs >> 8);
        csd[9] = (uint8_t)cs;
        cc = crc16(csd, 16);
        q(n, 0x00); q(n, 0xff); q(n, 0xfe);
        memcpy(n->out + n->outlen, csd, 16); n->outlen += 16;
        q(n, (uint8_t)(cc >> 8)); q(n, (uint8_t)cc);
        break;
    }
    case 10: {                  /* CID */
        uint8_t cid[16] = { 0x03, 'S', 'D', 'S', 'I', 'M', 'L', 'K', 0x10, 1, 2, 3, 4, 0x01, 0x1a, 0x01 };
        uint16_t cc = crc16(cid, 16);
        q(n, 0x00); q(n, 0xff); q(n, 0xfe);
        memcpy(n->out + n->outlen, cid, 16); n->outlen += 16;
        q(n, (uint8_t)(cc >> 8)); q(n, (uint8_t)cc);
        break;
    }
    case 13: q(n, 0x00); q(n, 0x00); break;
    case 17: q(n, 0x00); q_block(n, arg); break;
    case 18: q(n, 0x00); n->raddr = arg; q_block(n, n->raddr++); n->sdst = SD_RDMULTI; break;
    case 12: n->sdst = SD_CMD; q(n, 0xff); q(n, 0x00); q(n, 0x00); q(n, 0xff); break;
    case 24: q(n, 0x00); n->waddr = arg; n->sdst = SD_WRWAIT; break;
    case 25: q(n, 0x00); n->waddr = arg; n->sdst = SD_MWRWAIT; break;
    default:
        if (n->verbose) nlog(n, PSDNODE_LOG_DIAG, "SD unbekannter CMD%d", c);
        q(n, 0x04);             /* illegal command */
        break;
    }
}

static uint8_t sd_byte(psdnode_t *n, uint8_t in)
{
    uint8_t o = 0xff;
    if (!card_ok(n)) {
        return 0xff;            /* Karte gezogen: keine Antwort */
    }
    if (n->sd_ss) {
        return 0xff;
    }
    if (n->outpos < n->outlen) {
        o = n->out[n->outpos++];
    } else if (n->sdst == SD_RDMULTI) {
        n->outlen = n->outpos = 0;
        q_block(n, n->raddr++);
        o = n->out[n->outpos++];
    }
    switch (n->sdst) {
    case SD_CMD:
    case SD_RDMULTI:
        if (n->cmdlen == 0 && (in & 0xc0) != 0x40) {
            break;
        }
        n->cmd[n->cmdlen++] = in;
        if (n->cmdlen == 6) {
            n->cmdlen = 0;
            if (n->sdst == SD_RDMULTI && (n->cmd[0] & 0x3f) != 12) {
                break;
            }
            sd_command(n);
        }
        break;
    case SD_WRWAIT:
    case SD_MWRWAIT:
        if (in == 0xfe || in == 0xfc) {
            n->wpos = 0;
            n->sdst = n->sdst == SD_WRWAIT ? SD_WRDATA : SD_MWRDATA;
        } else if (in == 0xfd && n->sdst == SD_MWRWAIT) {
            n->outlen = n->outpos = 0;
            q(n, 0xff); q(n, 0x00); q(n, 0x00); q(n, 0xff);
            n->sdst = SD_CMD;
        } else if ((in & 0xc0) == 0x40) {
            /* Befehl statt Datentoken: bei der Einzelblock-Schreibung haette
               die Karte sonst festgesteckt und auch CMD0 ueberhoert */
            if (n->sdst == SD_WRWAIT) sd_diag(n, "Befehl statt Datentoken", n->sdst, n->wpos);
            n->sdst = SD_CMD;
            n->cmd[0] = in;
            n->cmdlen = 1;
        }
        break;
    case SD_WRDATA:
    case SD_MWRDATA:
        n->wbuf[n->wpos++] = in;
        if (n->wpos == 514) {
            if (n->waddr < n->img_blocks) {
                blkdev_write(n->blk, n->waddr, n->wbuf);
            }
            n->waddr++;
            n->outlen = n->outpos = 0;
            q(n, 0x05); q(n, 0x00); q(n, 0x00); q(n, 0xff);
            n->sdst = n->sdst == SD_WRDATA ? SD_CMD : SD_MWRWAIT;
        }
        break;
    }
    return o;
}

static void spi_out(struct avr_irq_t *irq, uint32_t value, void *param)
{
    psdnode_t *n = param;
    uint8_t r;
    (void)irq;
    n->spi_n++;
    r = sd_byte(n, (uint8_t)value);
    avr_raise_irq(avr_io_getirq(n->avr, AVR_IOCTL_SPI_GETIRQ(0), SPI_IRQ_INPUT), r);
}

static void ss_change(struct avr_irq_t *irq, uint32_t value, void *param)
{
    psdnode_t *n = param;
    (void)irq;
    n->sd_ss = value ? 1 : 0;
    probe(n, PSDNODE_PROBE_SD_SS, n->sd_ss);
    if (n->sd_ss) {
        n->cmdlen = 0;
        n->outlen = n->outpos = 0;      /* Rest einer Antwort verfaellt */
    }
}

/* Kartenschalter PD5 (low = Karte da), Schreibschutz PD6 (high = geschuetzt);
   ein gezogener USB-Stick zieht PD5 hoch */
static void card_poll(psdnode_t *n)
{
    int now = card_ok(n);
    if (now != n->card_was) {
        n->card_was = now;
        pin(n, 'D', 5, !now);
    }
}

/* ------------------------------------------------------------ Bedienfeld */

/* E (PD4): bei jeder Aenderung RS (PD3) und DB4-DB7 (PB0-3) mitgeben */
static void lcd_e(struct avr_irq_t *irq, uint32_t value, void *param)
{
    psdnode_t *n = param;
    int rs = (n->avr->data[A_PORTD] >> 3) & 1;
    uint8_t nib = n->avr->data[A_PORTB] & 0x0f;
    (void)irq;
    if (n->panel) {
        psdpanel_obj_lcd_pins(n->panel, value ? 1 : 0, (uint8_t)rs, nib);
    } else if (n->cb.lcd) {
        n->cb.lcd(n->cb.ctx, psdnode_now(n), value ? 1 : 0, rs, nib);
    }
}

static int i2c_start(psdnode_t *n, uint8_t a, int rd)
{
    if (n->panel) return psdpanel_obj_i2c_start(n->panel, a, (uint8_t)rd);
    return n->cb.i2c_start ? n->cb.i2c_start(n->cb.ctx, psdnode_now(n), a, rd) : 0;
}

static int i2c_write(psdnode_t *n, uint8_t b)
{
    if (n->panel) return psdpanel_obj_i2c_write(n->panel, b);
    return n->cb.i2c_write ? n->cb.i2c_write(n->cb.ctx, psdnode_now(n), b) : 0;
}

static uint8_t i2c_read(psdnode_t *n)
{
    if (n->panel) return psdpanel_obj_i2c_read(n->panel);
    return n->cb.i2c_read ? n->cb.i2c_read(n->cb.ctx, psdnode_now(n)) : 0xff;
}

static void i2c_stop(psdnode_t *n)
{
    if (n->panel) psdpanel_obj_i2c_stop(n->panel);
    else if (n->cb.i2c_stop) n->cb.i2c_stop(n->cb.ctx, psdnode_now(n));
}

/* I2C wie softi2c.c des petSD+: SCL PC0, SDA PC1, offener Kollektor ueber
   DDR (DDR=1 und PORT=0 zieht auf low). Slave auf Pin-Ebene fuer
   ATtiny25 und DS3231; SDA des Slaves als externer Pegel. */
static void i2c_step(psdnode_t *n)
{
    uint8_t ddr = n->avr->data[A_DDRC], port = n->avr->data[A_PORTC];
    int scl = (ddr & 1) ? (port & 1) : 1;
    int sda = (ddr & 2) ? ((port >> 1) & 1) : 1;      /* Pegel des Masters */

    if (scl && n->i2c_pscl) {
        if (n->i2c_psda && !sda) {                     /* START (auch wiederholt) */
            n->i2c_st = I2C_RX; n->i2c_nbit = 0; n->i2c_sh = 0; n->i2c_addr_phase = 1; n->i2c_low = 0;
        } else if (!n->i2c_psda && sda) {              /* STOP */
            if (n->i2c_sel) {
                i2c_stop(n);
            }
            n->i2c_sel = 0; n->i2c_st = I2C_IDLE; n->i2c_low = 0;
        }
    }
    if (!n->i2c_pscl && scl) {                         /* steigende Flanke: abtasten */
        if (n->i2c_st == I2C_RX) {
            n->i2c_sh = (uint8_t)((n->i2c_sh << 1) | sda);
            n->i2c_nbit++;
        } else if (n->i2c_st == I2C_TXACK) {
            n->i2c_nack = sda;
        }
    }
    if (n->i2c_pscl && !scl) {                         /* fallende Flanke: weiter */
        switch (n->i2c_st) {
        case I2C_RX:
            if (n->i2c_nbit == 8) {
                if (n->i2c_addr_phase) {
                    n->i2c_rw = n->i2c_sh & 1;
                    n->i2c_sel = i2c_start(n, (uint8_t)(n->i2c_sh >> 1), n->i2c_rw);
                    n->i2c_ack = n->i2c_sel;
                    n->i2c_after_addr = 1;
                    n->i2c_addr_phase = 0;
                } else {
                    n->i2c_ack = n->i2c_sel && i2c_write(n, n->i2c_sh);
                    n->i2c_after_addr = 0;
                }
                n->i2c_low = n->i2c_ack;
                n->i2c_st = I2C_RXACK;
            }
            break;
        case I2C_RXACK:
            n->i2c_low = 0;
            if (!n->i2c_ack) {
                n->i2c_st = I2C_IDLE;
            } else if (n->i2c_rw && n->i2c_after_addr) {
                n->i2c_tx = i2c_read(n); n->i2c_nbit = 0;
                n->i2c_low = !(n->i2c_tx & 0x80);
                n->i2c_st = I2C_TX;
            } else {
                n->i2c_st = I2C_RX; n->i2c_nbit = 0; n->i2c_sh = 0;
            }
            break;
        case I2C_TX:
            if (++n->i2c_nbit < 8) {
                n->i2c_low = !((n->i2c_tx << n->i2c_nbit) & 0x80);
            } else {
                n->i2c_low = 0;
                n->i2c_st = I2C_TXACK;
            }
            break;
        case I2C_TXACK:
            if (!n->i2c_nack) {
                n->i2c_tx = i2c_read(n); n->i2c_nbit = 0;
                n->i2c_low = !(n->i2c_tx & 0x80);
                n->i2c_st = I2C_TX;
            } else {
                n->i2c_low = 0;
                n->i2c_st = I2C_IDLE;
            }
            break;
        }
    }
    n->i2c_pscl = scl;
    n->i2c_psda = sda;
    if (n->i2c_low != n->i2c_low_pub) {
        n->i2c_low_pub = n->i2c_low;
        pin(n, 'C', 1, !n->i2c_low);
    }
}

static void i2c_reset(psdnode_t *n)
{
    n->i2c_st = I2C_IDLE;
    n->i2c_low = 0;
    n->i2c_low_pub = -1;
    n->i2c_pscl = n->i2c_psda = 1;
    n->i2c_sel = 0;
}

/* nach jedem Befehl I2C, jede simulierte Millisekunde Bedienfeld */
static void panel_step(psdnode_t *n)
{
    uint8_t k;
    if (n->i2c_on) {
        i2c_step(n);
    }
    if (!n->panel || sim_ps(n) < n->panel_next) {
        return;
    }
    n->panel_next = sim_ps(n) + 1000000000ULL;
    k = psdpanel_obj_tick(n->panel, sim_ps(n) / 1e9);
    {
        /* LEDs des petSD+: BUSY PD1 (gruen), DIRTY PD0 (rot), aktiv high */
        uint8_t on = n->avr->data[A_PORTD] & n->avr->data[A_DDRD];
        psdpanel_obj_leds(n->panel, (uint8_t)(((on >> 1) & 1) | ((on & 1) << 1)));
    }
    if (k != n->panel_keys) {
        n->panel_keys = k;
        if (!n->host_mv) set_adc(n);
    }
    if (n->cb.display || n->cb.display_cursor) {
        char t[sizeof n->disp];
        int32_t r, c, l, b;
        psdnode_cursor_t cur;
        int text_changed;
        psdpanel_obj_text(n->panel, t, sizeof t);
        psdpanel_obj_cursor(n->panel, &r, &c, &l, &b);
        cur.row = r; cur.col = c; cur.line = l; cur.blink = b;
        text_changed = !n->disp_valid || strcmp(t, n->disp);
        if (text_changed || memcmp(&cur, &n->cur, sizeof cur)) {
            memcpy(n->disp, t, sizeof t);
            n->cur = cur;
            n->disp_valid = 1;
            if (n->cb.display_cursor) {
                n->cb.display_cursor(n->cb.ctx, psdnode_now(n), n->disp, &n->cur);
            } else if (text_changed) {
                n->cb.display(n->cb.ctx, psdnode_now(n), n->disp);
            }
        }
    }
}

static void leds_probe(psdnode_t *n)
{
    uint8_t on = n->avr->data[A_PORTD] & n->avr->data[A_DDRD];
    probe(n, PSDNODE_PROBE_LED_BUSY, (on >> 1) & 1);
    probe(n, PSDNODE_PROBE_LED_DIRTY, on & 1);
}

/* ------------------------------------------------------------- IEEE-Bus */

/* INT0 (ATN) laeuft: Einsprung an Vektor 1 (Adresse 4) bis zum reti */
static void isr_track(psdnode_t *n)
{
    unsigned sp = n->avr->data[0x5d] | (n->avr->data[0x5e] << 8);
    if (n->avr->pc == 0x0004) {
        if (!n->isr_on) {
            n->isr_on = 1;
            n->isr_sp = sp + 2;
            probe(n, PSDNODE_PROBE_ATN_ISR, 1);
        }
    } else if (n->isr_on && sp >= n->isr_sp) {
        n->isr_on = 0;
        probe(n, PSDNODE_PROBE_ATN_ISR, 0);
    }
}

/* Diagnose (verbose >= 1): Byte angenommen (eigenes NRFD low, NDAC frei),
   DAV ist laengst wieder high, aber die Firmware zieht NDAC nicht -> PC und
   Stapel ausgeben (einmal je Haenger, nach 1 ms) */
static void hang_check(psdnode_t *n)
{
    int cond = n->ext_valid && (n->pub_pull & PSDNODE_IEEE_NRFD) && !(n->pub_pull & PSDNODE_IEEE_NDAC)
               && !(n->ext_pull & PSDNODE_IEEE_DAV);
    uint64_t t = psdnode_now(n);
    if (!cond) { n->hang_since = 0; n->hang_told = 0; return; }
    if (!n->hang_since) n->hang_since = t;
    if (!n->hang_told && t - n->hang_since > 1000000000ULL) {
        unsigned sp = n->avr->data[0x5d] | (n->avr->data[0x5e] << 8), k;
        char buf[200];
        int len = 0;
        n->hang_told = 1;
        for (k = 1; k <= 24 && sp + k < 0x4100; k++)
            len += snprintf(buf + len, sizeof buf - (size_t)len, " %02x", n->avr->data[sp + k]);
        nlog(n, PSDNODE_LOG_DIAG, "HAENGER PC %05x SP %04x ATN %s Stapel:%s", n->avr->pc, sp,
             (n->ext_pull & PSDNODE_IEEE_ATN) ? "low" : "high", buf);
    }
}

/* Bus der anderen (pull/data: gesetzt = low) auf die AVR-Eingaenge */
static void apply_ext(psdnode_t *n, uint8_t l, uint8_t d)
{
    int i;
    uint8_t ch = n->ext_valid ? (uint8_t)(l ^ n->ext_pull) : 0xff;
    uint8_t cd = n->ext_valid ? (uint8_t)(d ^ n->ext_data) : 0xff;
    if (ch & PSDNODE_IEEE_ATN)  pin(n, 'D', 2, !(l & PSDNODE_IEEE_ATN));
    if (ch & PSDNODE_IEEE_IFC)  pin(n, 'C', 2, !(l & PSDNODE_IEEE_IFC));
    if (ch & PSDNODE_IEEE_NRFD) pin(n, 'C', 7, !(l & PSDNODE_IEEE_NRFD));
    if (ch & PSDNODE_IEEE_NDAC) pin(n, 'C', 6, !(l & PSDNODE_IEEE_NDAC));
    if (ch & PSDNODE_IEEE_DAV)  pin(n, 'C', 5, !(l & PSDNODE_IEEE_DAV));
    if (ch & PSDNODE_IEEE_EOI)  pin(n, 'C', 4, !(l & PSDNODE_IEEE_EOI));
    for (i = 0; i < 7; i++) {
        if (cd & (1 << i)) pin(n, 'A', i, !(d & (1 << i)));
    }
    if (cd & 0x80) pin(n, 'D', 7, !(d & 0x80));
    if (n->verbose > 2 && (ch || cd)) nlog(n, PSDNODE_LOG_DIAG, "Bus -> AVR %02x/%02x", l, d);
    n->ext_pull = l;
    n->ext_data = d;
    n->ext_valid = 1;
}

/* Ausgaenge des AVR ueber die 75160/75161 auf den Bus */
static int drives(uint8_t ddr, uint8_t port, int bit)
{
    return (ddr & (1 << bit)) && !(port & (1 << bit));
}

static void publish(psdnode_t *n)
{
    const uint8_t *dt = n->avr->data;
    uint8_t ddrc = dt[A_DDRC], portc = dt[A_PORTC];
    uint8_t ddra = dt[A_DDRA], porta = dt[A_PORTA];
    uint8_t ddrd = dt[A_DDRD], portd = dt[A_PORTD];
    int te = (portc & 0x08) && (ddrc & 0x08);
    uint8_t p = 0, d = 0;
    int i;
    if (te) {
        if (drives(ddrc, portc, 5)) p |= PSDNODE_IEEE_DAV;
        if (drives(ddrc, portc, 4)) p |= PSDNODE_IEEE_EOI;
        for (i = 0; i < 7; i++) {
            if (drives(ddra, porta, i)) d |= (uint8_t)(1 << i);
        }
        if (drives(ddrd, portd, 7)) d |= 0x80;
    } else {
        if (drives(ddrc, portc, 7)) p |= PSDNODE_IEEE_NRFD;
        if (drives(ddrc, portc, 6)) p |= PSDNODE_IEEE_NDAC;
    }
    if (te != n->pub_te) {
        n->pub_te = te;
        probe(n, PSDNODE_PROBE_TE, te);
    }
    if (!n->pub_valid || p != n->pub_pull || d != n->pub_data) {
        n->pub_valid = 1;
        n->pub_pull = p;
        n->pub_data = d;
        n->out_changed = 1;
        if (n->verbose > 1) nlog(n, PSDNODE_LOG_DIAG, "AVR -> Bus %02x/%02x%s", p, d, te ? " (TE)" : "");
        n->cb.bus_out(n->cb.ctx, psdnode_now(n), p, d);
    }
}

void psdnode_bus_in(psdnode_t *n, uint64_t t, uint8_t lines, uint8_t data)
{
    uint64_t now = psdnode_now(n);
    if (t <= now && n->q_n == 0) {
        if (t < now && n->verbose >= 2)
            nlog(n, PSDNODE_LOG_DIAG, "Buseingang %.6f us zu spaet (%02x/%02x)", (now - t) / 1e6, lines, data);
        apply_ext(n, lines, data);
        return;
    }
    if (n->q_n == n->q_cap) {
        size_t cap = n->q_cap ? n->q_cap * 2 : 64, i;
        bus_ev_t *nq = malloc(cap * sizeof *nq);
        if (!nq) return;
        for (i = 0; i < n->q_n; i++) nq[i] = n->q[(n->q_head + i) % n->q_cap];
        free(n->q);
        n->q = nq;
        n->q_cap = cap;
        n->q_head = 0;
    }
    n->q[(n->q_head + n->q_n) % n->q_cap] = (bus_ev_t){ t, lines, data };
    n->q_n++;
}

/* faellige Buseingaenge anlegen */
static void apply_due(psdnode_t *n)
{
    uint64_t now = psdnode_now(n);
    while (n->q_n && n->q[n->q_head].t <= now) {
        bus_ev_t e = n->q[n->q_head];
        n->q_head = (n->q_head + 1) % n->q_cap;
        n->q_n--;
        apply_ext(n, e.l, e.d);
    }
}

/* --------------------------------------------------------- UART, Konsole */

static void line_char(psdnode_t *n, char *line, int *len, size_t size, uint8_t c, int console)
{
    if (c == '\n' || *len == (int)size - 1) {
        line[*len] = 0;
        if (!console) {
            nlog(n, PSDNODE_LOG_UART, "%s", line);
        } else if (line[0] == '!') {
            nlog(n, PSDNODE_LOG_STATUS, "%s", line + 1);
        } else {
            nlog(n, PSDNODE_LOG_CONSOLE, "%s", line);
        }
        *len = 0;
        if (c == '\n') return;
    }
    if (c != '\r' && c != '\n') line[(*len)++] = (char)c;
}

/* UART0 (Debugausgabe der Firmware, falls eingebaut) */
static void uart_out(struct avr_irq_t *irq, uint32_t value, void *param)
{
    psdnode_t *n = param;
    (void)irq;
    line_char(n, n->uart_line, &n->uart_n, sizeof n->uart_line, (uint8_t)value, 0);
}

/* Konsolenregister (simavr-Konsole) */
static void console_write(struct avr_t *a, avr_io_addr_t addr, uint8_t v, void *param)
{
    psdnode_t *n = param;
    a->data[addr] = v;
    line_char(n, n->con_line, &n->con_n, sizeof n->con_line, v, 1);
}

/* ------------------------------------------------------------ Anlegen */

/* Feste Eingaenge nach dem Anlegen bzw. Reset */
static void inputs_init(psdnode_t *n)
{
    pin(n, 'D', 5, !n->card_was);       /* Karte da = low */
    pin(n, 'D', 6, n->write_protect);
    pin(n, 'C', 0, 1);                  /* I2C-Leitungen hoch */
    pin(n, 'C', 1, 1);
}

static void err_set(char *err, size_t errlen, const char *fmt, const char *a)
{
    if (err && errlen) snprintf(err, errlen, fmt, a ? a : "");
}

/* Groesse der Konfiguration in Version 1.0 (bis einschliesslich i2c_stop) */
#define CFG_SIZE_1_0 (offsetof(psdnode_config_t, cb) + offsetof(psdnode_callbacks_t, display_cursor))

psdnode_t *psdnode_new(const psdnode_config_t *ucfg, char *err, size_t errlen)
{
    elf_firmware_t fw;
    psdnode_t *n;
    uint16_t con;
    psdnode_config_t cfgbuf;
    const psdnode_config_t *cfg = &cfgbuf;

    /* aeltere Hosts (kleinere size): fehlende Felder sind 0/NULL */
    memset(&cfgbuf, 0, sizeof cfgbuf);
    if (ucfg && ucfg->size >= CFG_SIZE_1_0) {
        memcpy(&cfgbuf, ucfg, ucfg->size < sizeof cfgbuf ? ucfg->size : sizeof cfgbuf);
    }
    if (!ucfg || ucfg->size < CFG_SIZE_1_0 || !cfg->cb.bus_out || !cfg->cb.log) {
        err_set(err, errlen, "%sKonfiguration unvollstaendig (size, bus_out, log)", NULL);
        return NULL;
    }
    n = calloc(1, sizeof *n);
    if (!n) {
        err_set(err, errlen, "%skein Speicher", NULL);
        return NULL;
    }
    n->cb = cfg->cb;
    n->verbose = cfg->verbose;
    n->start_ps = cfg->start_ps;
    n->ee_path = cfg->eeprom ? strdup(cfg->eeprom) : NULL;
    n->card_present = cfg->card_present;
    n->write_protect = cfg->write_protect;
    n->sd_ss = 1;
    n->idle = 1;
    n->sdst = SD_CMD;
    n->ext_valid = 0;
    for (int i = 0; i < PSDNODE_PROBE_COUNT; i++) n->probe_val[i] = -1;   /* erste Meldung sicher */
    n->refs[0] = (port_ref_t){ n, 0 };
    n->refs[1] = (port_ref_t){ n, 2 };
    n->refs[2] = (port_ref_t){ n, 3 };

    memset(&fw, 0, sizeof fw);
    if (!cfg->firmware || elf_read_firmware(cfg->firmware, &fw)) {
        err_set(err, errlen, "%s nicht lesbar", cfg->firmware);
        psdnode_free(n);
        return NULL;
    }
    n->avr = avr_make_mcu_by_name("atmega1284p");
    if (!n->avr) {
        err_set(err, errlen, "%ssimavr kennt atmega1284p nicht", NULL);
        psdnode_free(n);
        return NULL;
    }
    avr_init(n->avr);
    n->avr->frequency = F_XTAL;
    n->avr->avcc = 5000;
    n->avr->aref = 5000;
    n->avr->vcc = 5000;
    n->avr->log = n->verbose > 2 ? 3 : 1;
    avr_load_firmware(n->avr, &fw);
    n->cur_hz = F_XTAL;
    n->ps_cycle = 1000000000000ULL / F_XTAL;
    n->min_sp = 0xffff;

    /* Konsole: Register aus dem ELF (simavr hat dort schon seinen eigenen
       Haken eingetragen - ersetzen) oder die feste Adresse */
    con = fw.console_register_addr ? fw.console_register_addr : PSDNODE_CONSOLE_ADDR;
    if (fw.console_register_addr) {
        avr_io_addr_t io = AVR_DATA_TO_IO(con);
        n->avr->io[io].w.c = console_write;
        n->avr->io[io].w.param = n;
    } else {
        avr_register_io_write(n->avr, con, console_write, n);
    }

    ee_load(n);

    if (cfg->card) {
        n->blk = blkdev_open(cfg->card, &n->img_blocks, "psdnode");
        if (!n->blk) {
            err_set(err, errlen, "Karte %s nicht lesbar", cfg->card);
            psdnode_free(n);
            return NULL;
        }
    }
    n->card_was = card_ok(n);

    avr_irq_register_notify(avr_io_getirq(n->avr, AVR_IOCTL_SPI_GETIRQ(0), SPI_IRQ_OUTPUT), spi_out, n);
    {
        uint32_t f = 0;
        avr_ioctl(n->avr, AVR_IOCTL_UART_GET_FLAGS('0'), &f);
        f &= ~AVR_UART_FLAG_STDIO;
        avr_ioctl(n->avr, AVR_IOCTL_UART_SET_FLAGS('0'), &f);
        avr_irq_register_notify(avr_io_getirq(n->avr, AVR_IOCTL_UART_GETIRQ('0'), UART_IRQ_OUTPUT), uart_out, n);
    }
    avr_irq_register_notify(avr_io_getirq(n->avr, AVR_IOCTL_IOPORT_GETIRQ('B'), 4), ss_change, n);
    avr_irq_register_notify(avr_io_getirq(n->avr, AVR_IOCTL_IOPORT_GETIRQ('A'), IOPORT_IRQ_REG_PIN), pin_read, &n->refs[0]);
    avr_irq_register_notify(avr_io_getirq(n->avr, AVR_IOCTL_IOPORT_GETIRQ('C'), IOPORT_IRQ_REG_PIN), pin_read, &n->refs[1]);
    avr_irq_register_notify(avr_io_getirq(n->avr, AVR_IOCTL_IOPORT_GETIRQ('D'), IOPORT_IRQ_REG_PIN), pin_read, &n->refs[2]);
    avr_register_io_write(n->avr, 0x61, clkpr_write, n);     /* CLKPR */

    inputs_init(n);
    set_adc(n);                         /* Ruhewert, keine Taste */

    i2c_reset(n);
    if (cfg->panel) {
        n->panel = psdpanel_new(cfg->web_port, cfg->keys_hold, (uint32_t)(n->verbose > 1), cfg->rtc_epoch);
        if (!n->panel) {
            err_set(err, errlen, "%sBedienfeld nicht angelegt", NULL);
            psdnode_free(n);
            return NULL;
        }
        n->i2c_on = 1;
        n->panel_keys = psdpanel_obj_tick(n->panel, 0);
        set_adc(n);
    } else {
        n->i2c_on = n->cb.i2c_start != NULL;
    }
    if (n->panel || n->cb.lcd) {
        avr_irq_register_notify(avr_io_getirq(n->avr, AVR_IOCTL_IOPORT_GETIRQ('D'), 4), lcd_e, n);
    }

    publish(n);
    return n;
}

void psdnode_free(psdnode_t *n)
{
    if (!n) return;
    if (n->avr) {
        psdnode_flush(n);
        avr_terminate(n->avr);
        free(n->avr);
    }
    if (n->blk) blkdev_close(n->blk);
    if (n->panel) psdpanel_free(n->panel);
    free(n->q);
    free(n->ee_path);
    free(n);
}

/* ------------------------------------------------------------------ Lauf */

psdnode_status_t psdnode_run_until(psdnode_t *n, uint64_t t, unsigned flags, uint64_t *now_ps)
{
    psdnode_status_t res = PSDNODE_OK;
    if (n->halted) {
        res = n->halted == cpu_Crashed ? PSDNODE_CRASHED : PSDNODE_HALTED;
        goto out;
    }
    n->out_changed = 0;
    while (psdnode_now(n) < t) {
        int st;
        unsigned sp;
        apply_due(n);
        st = avr_run(n->avr);
        isr_track(n);
        sp = n->avr->data[0x5d] | (n->avr->data[0x5e] << 8);
        if (sp < n->min_sp) n->min_sp = sp;
        if (st == cpu_Done || st == cpu_Crashed) {
            n->halted = st;
            nlog(n, PSDNODE_LOG_DIAG, "AVR angehalten (%d) bei PC %04x", st, n->avr->pc);
            res = st == cpu_Crashed ? PSDNODE_CRASHED : PSDNODE_HALTED;
            break;
        }
        if (n->verbose) hang_check(n);
        publish(n);
        leds_probe(n);
        panel_step(n);
        ee_poll(n);
        card_poll(n);
        if ((flags & PSDNODE_STOP_ON_OUTPUT) && n->out_changed) {
            res = PSDNODE_OUTPUT;
            break;
        }
    }
out:
    if (now_ps) *now_ps = psdnode_now(n);
    return res;
}

void psdnode_reset(psdnode_t *n, uint64_t t)
{
    uint64_t base;
    if (t > psdnode_now(n)) psdnode_run_until(n, t, 0, NULL);
    base = sim_ps(n);
    n->cyc_base += n->avr->cycle;
    avr_reset(n->avr);                  /* loescht I/O-Register, cycle = 0 */
    n->clk_ps = base;
    n->clk_cyc = n->avr->cycle;
    n->cur_hz = F_XTAL;
    n->ps_cycle = 1000000000000ULL / F_XTAL;
    n->avr->frequency = F_XTAL;
    n->halted = 0;
    n->isr_on = 0;
    n->uart_n = n->con_n = 0;
    n->started = 0;
    n->cmdlen = 0;
    n->outlen = n->outpos = 0;
    n->sdst = SD_CMD;
    i2c_reset(n);
    pins_reapply(n);
    set_adc(n);
    if (n->verbose) nlog(n, PSDNODE_LOG_DIAG, "Reset");
    publish(n);
    leds_probe(n);
}

/* ---------------------------------------------------------------- Eingaenge */

void psdnode_set_keys(psdnode_t *n, uint32_t mv)
{
    n->host_mv = mv;
    set_adc(n);
}

void psdnode_set_card(psdnode_t *n, int present, int write_protect)
{
    n->card_present = present;
    if (write_protect != n->write_protect) {
        n->write_protect = write_protect;
        pin(n, 'D', 6, write_protect);
    }
    card_poll(n);
}

/* ---------------------------------------------------------------- Diagnose */

void psdnode_get_state(const psdnode_t *n, psdnode_state_t *st)
{
    psdnode_state_t s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    s.pc = n->avr->pc;
    s.sp = (uint16_t)(n->avr->data[0x5d] | (n->avr->data[0x5e] << 8));
    s.min_sp = (uint16_t)n->min_sp;
    s.cycles = n->cyc_base + n->avr->cycle;
    s.hz = n->cur_hz;
    s.bus_lines = n->pub_pull;
    s.bus_data = n->pub_data;
    s.ext_lines = n->ext_pull;
    s.ext_data = n->ext_data;
    memcpy(st, &s, st->size && st->size < sizeof s ? st->size : sizeof s);
}
