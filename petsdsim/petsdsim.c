/*
 * petsdsim.c - petSD+ (NODISKEMU, ATmega1284P) in simavr am simlink-IEEE-Bus
 *
 *   petsdsim [-v] [-l lookahead_us] [-w port | -p] [-k tasten] [-t ms] [-e eeprom|-]
 *            [-g vcd-verzeichnis [-G ruhezeit_ms]] firmware.elf sdkarte.img bus|-
 *
 * Seit 5.12.2026 eine duenne Huelle um den Knoten psdnode (psdnode.h): die
 * Firmware laeuft unveraendert in simavr (16 MHz, IEC 8 MHz per CLKPR), die
 * IEEE-Pins gehen ueber ein Modell der Treiber 75160/75161 auf den
 * simlink-Bus, die SD-Karte ist eine Abbilddatei oder ein Laufwerk. Mit -p
 * oder -w kommt das Bedienfeld dazu (psdpanel: LCD, Tasten, ATtiny25,
 * DS3231; Webseite mit -w port); sonst fehlen LCD, RTC und I2C-Baustein und
 * die Tasten stehen auf "keine Taste".
 *
 * EEPROM des ATmega1284P (4 KB) in einer Datei, Vorgabe PETSD.EEP im
 * aktuellen Verzeichnis (-e datei, -e - = nicht speichern).
 *
 * Bus "-": ohne simlink allein laufen (nur Bedienfeld/SD-Karte), Ende nach
 * -t ms simulierter Zeit.
 *
 * Zeitkopplung: konservativ wie die VICE-Busmodule, aber mit Vorausschau
 * L: Eingaenge vom Bus wirken L spaeter auf den AVR. Damit darf der AVR bis
 * Fortschritt der anderen + L rechnen, und beide Seiten kommen je Runde um
 * L voran (statt um 1 ps). Fuer den IEEE-Handshake ist eine Verzoegerung von
 * wenigen us unerheblich (keine physikalische Groesse).
 *
 * Umgebung: PSD_HANG=1 (Haenger-Diagnose), PSD_RTC_START=<Unix-Sekunden>
 * (DS3231 in simulierter Zeit ab dort), PSD2_LCDDUMP=1 (jede Aenderung der
 * Anzeige ausgeben).
 */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "psdnode.h"
#include "simlink.h"
#include "buscap.h"

static volatile sig_atomic_t stop = 0;
static void on_sig(int s) { (void)s; stop = 1; }

static int verbose = 0;
static simlink_t *sl;
static int slot = -1;
static uint64_t off;            /* Startzeit am Bus */
static uint64_t look = 2000000; /* Vorausschau in ps */

/* ------------------------------------------------------- VCD (-g) als Host */

static int cap_on = 0;
static uint8_t cap_pp, cap_pd, cap_ap, cap_ad;
static int cap_te, cap_ss = 1, cap_isr, cap_pv;
/* Eingaenge wirken erst zur Zeit t (Vorausschau): fuer den Mitschnitt in
   Zeitreihenfolge vormerken */
static struct { uint64_t t; uint8_t l, d; } capq[4096];
static unsigned capq_h, capq_n;

static void cap_write(uint64_t t)
{
    buscap_state(t, cap_pv ? cap_pp : 0, cap_pv ? cap_pd : 0, cap_ap, cap_ad, cap_te, cap_ss, cap_isr);
}

static void cap_flush(uint64_t t)
{
    while (capq_n && capq[capq_h].t <= t) {
        cap_pp = capq[capq_h].l;
        cap_pd = capq[capq_h].d;
        cap_pv = 1;
        cap_write(capq[capq_h].t);
        capq_h = (capq_h + 1) % 4096;
        capq_n--;
    }
}

static void cap_ext(uint64_t t, uint8_t l, uint8_t d)
{
    if (!cap_on) return;
    if (capq_n == 4096) cap_flush(UINT64_MAX);
    capq[(capq_h + capq_n) % 4096].t = t;
    capq[(capq_h + capq_n) % 4096].l = l;
    capq[(capq_h + capq_n) % 4096].d = d;
    capq_n++;
}

/* ---------------------------------------------------------------- Rueckrufe */

static void cb_bus_out(void *ctx, uint64_t t, uint8_t lines, uint8_t data)
{
    (void)ctx;
    if (cap_on) {
        cap_flush(t);
        cap_ap = lines;
        cap_ad = data;
        cap_write(t);
    }
    if (sl && slot >= 0) {
        simlink_set(sl, slot, t, lines, data);
    }
}

static void cb_probe(void *ctx, uint64_t t, psdnode_probe_t id, int v)
{
    (void)ctx;
    if (!cap_on) return;
    cap_flush(t);
    switch (id) {
    case PSDNODE_PROBE_TE:      cap_te = v; break;
    case PSDNODE_PROBE_SD_SS:   cap_ss = v; break;
    case PSDNODE_PROBE_ATN_ISR: cap_isr = v; break;
    default: return;
    }
    cap_write(t);
}

static void cb_log(void *ctx, uint64_t t, psdnode_log_kind_t kind, const char *text)
{
    (void)ctx;
    switch (kind) {
    case PSDNODE_LOG_UART:    fprintf(stderr, "petsdsim %10.3f ms: UART %s\n", t / 1e9, text); break;
    case PSDNODE_LOG_CONSOLE: fprintf(stderr, "petsdsim %10.3f ms: LOG %s\n", t / 1e9, text); break;
    case PSDNODE_LOG_STATUS:  fprintf(stderr, "petsdsim %10.3f ms: STATUS %s\n", t / 1e9, text); break;
    default:                  fprintf(stderr, "petsdsim %10.3f ms: %s\n", t / 1e9, text); break;
    }
}

/* PSD2_LCDDUMP: jede Aenderung von Anzeige oder Cursor, Format wie psdpanel */
static void cb_display(void *ctx, uint64_t t, const char *lines, const psdnode_cursor_t *cur)
{
    char buf[512], *p;
    (void)ctx;
    snprintf(buf, sizeof buf, "%s", lines);
    fprintf(stderr, "psdpanel: LCD bei %.0f ms", (t - off) / 1e9);
    if ((cur->line || cur->blink) && cur->row >= 0) {
        fprintf(stderr, ", Cursor Zeile %d Spalte %d", cur->row + 1, cur->col + 1);
    }
    fputs("\n+--------------------+\n|", stderr);
    for (p = buf; *p; p++) {
        if (*p == '\n') fputs("|\n|", stderr);
        else fputc(*p, stderr);
    }
    fputs("|\n+--------------------+\n", stderr);
}

/* ------------------------------------------------------------ Hauptteil */

int main(int argc, char **argv)
{
    psdnode_config_t cfg;
    psdnode_t *node = NULL;
    psdnode_state_t st;
    char err[256];
    int c, panel_on = 0, panel_port = 0, rc = 0;
    const char *panel_hold = NULL, *ee_path = "PETSD.EEP", *cap_dir = NULL;
    double limit_ms = 0, cap_idle = 0;
    uint64_t done = 0, last_ext = 0;
    uint8_t q_l = 0, q_d = 0;           /* zuletzt vorgemerkter Buszustand */
    unsigned long warn_late = 0, warn_peek = 0;

    while ((c = getopt(argc, argv, "vl:w:pk:t:e:g:G:")) != -1) {
        switch (c) {
        case 'v': verbose++; break;
        case 'l': look = (uint64_t)(atof(optarg) * 1e6); break;
        case 'w': panel_on = 1; panel_port = atoi(optarg); break;   /* Bedienfeld + Webseite */
        case 'p': panel_on = 1; break;                              /* Bedienfeld ohne Webseite */
        case 'k': panel_on = 1; panel_hold = optarg; break;         /* Tasten ab Start */
        case 't': limit_ms = atof(optarg); break;                   /* Ende nach ms */
        case 'g': cap_on = 1; cap_dir = optarg; break;              /* VCD-Mitschnitte */
        case 'G': cap_idle = atof(optarg); break;                   /* Ruhezeit ms */
        case 'e': ee_path = strcmp(optarg, "-") ? optarg : NULL; break;  /* EEPROM-Datei */
        default: goto usage;
        }
    }
    if (argc - optind != 3) {
usage:
        fprintf(stderr, "usage: petsdsim [-v] [-l vorausschau_us] [-w port | -p] [-k tasten] [-t ms] [-e eeprom|-]\n"
                        "                [-g vcd-verzeichnis [-G ruhezeit_ms]] firmware.elf sdkarte.img bus|-\n");
        return 1;
    }
    if (cap_on) {
        buscap_init(cap_dir, cap_idle);
    }
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    memset(&cfg, 0, sizeof cfg);
    cfg.size = sizeof cfg;
    cfg.firmware = argv[optind];
    cfg.card = argv[optind + 1];
    cfg.eeprom = ee_path;
    cfg.card_present = 1;
    cfg.verbose = verbose;
    if (getenv("PSD_HANG") && cfg.verbose < 1) cfg.verbose = 1;
    cfg.panel = panel_on;
    cfg.web_port = (uint16_t)panel_port;
    cfg.keys_hold = panel_hold;
    cfg.rtc_epoch = getenv("PSD_RTC_START") ? strtoll(getenv("PSD_RTC_START"), NULL, 10) : 0;
    cfg.cb.bus_out = cb_bus_out;
    cfg.cb.log = cb_log;
    cfg.cb.probe = cb_probe;
    cfg.cb.display_cursor = getenv("PSD2_LCDDUMP") ? cb_display : NULL;

    if (strcmp(argv[optind + 2], "-") == 0) {
        /* allein: kein Bus, nur Bedienfeld und SD-Karte */
        node = psdnode_new(&cfg, err, sizeof err);
        if (!node) {
            fprintf(stderr, "petsdsim: %s\n", err);
            return 1;
        }
        fprintf(stderr, "petsdsim: %s, Karte %s, ohne Bus (%s)\n", argv[optind], argv[optind + 1],
                psdnode_version_string());
        while (!stop) {
            uint64_t now;
            uint64_t t = psdnode_now(node) + 1000000000ULL;       /* je 1 ms */
            if (limit_ms > 0 && t > (uint64_t)(limit_ms * 1e9)) t = (uint64_t)(limit_ms * 1e9);
            psdnode_status_t s = psdnode_run_until(node, t, 0, &now);
            if (cap_on) buscap_poll(now);
            if (s == PSDNODE_HALTED || s == PSDNODE_CRASHED) break;
            if (limit_ms > 0 && now / 1e9 >= limit_ms) break;
        }
        if (cap_on) buscap_close();
        psdnode_free(node);
        return 0;
    }

    sl = simlink_open(argv[optind + 2], SIMLINK_BUS_IEEE, 0, 0xff);
    if (!sl) {
        sl = simlink_open(argv[optind + 2], SIMLINK_BUS_IEEE, 1, 0xff);
    }
    if (!sl) {
        perror("simlink_open");
        return 1;
    }
    slot = simlink_attach(sl, SL_TYPE_AVR, 0);
    if (slot < 0) {
        fprintf(stderr, "petsdsim: kein freier Platz am Bus\n");
        return 1;
    }
    {
        int waited = 0;
        while (simlink_others(sl, slot) == 0 && !stop) {
            usleep(10000);
            if (++waited > 3000) {
                fprintf(stderr, "petsdsim: nach 30 s keine Gegenseite, Ende\n");
                return 1;
            }
        }
    }
    off = simlink_start_time(sl, slot);
    done = off;
    last_ext = off;
    cfg.start_ps = off;
    node = psdnode_new(&cfg, err, sizeof err);     /* veroeffentlicht den Ausgang */
    if (!node) {
        fprintf(stderr, "petsdsim: %s\n", err);
        return 1;
    }
    fprintf(stderr, "petsdsim: %s, Karte %s, Bus %s (%s)\n", argv[optind], argv[optind + 1],
            argv[optind + 2], psdnode_version_string());
    q_l = simlink_peek_others(sl, slot, off, &q_d);
    cap_ext(off, q_l, q_d);
    psdnode_bus_in(node, off, q_l, q_d);
    simlink_progress(sl, slot, done + 1);

    while (!stop) {
        int e = 0;
        uint64_t m = simlink_peers_progress(sl, slot, &e), upto, tc, target, now;
        psdnode_status_t s;
        if (e || simlink_others(sl, slot) == 0) {
            break;
        }
        /* Weiter, wenn m - 2 + look ueber done liegt (ohne Unterlauf
           gerechnet). Direkt nach dem Anmelden meldet VICE Fortschritt 0 oder
           1; dann ist von dort noch nichts endgueltig (kein upto), die
           Vorausschau gilt aber schon. */
        if (m == UINT64_MAX || m + look <= done + 2) {
            /* Vorausschau aufgebraucht: auf die anderen warten */
            m = m == UINT64_MAX ? m : simlink_wait_peers(sl, slot, done + 2 - look);
            if (simlink_others(sl, slot) == 0) {
                break;
            }
            if (m == UINT64_MAX) {
                usleep(1000);       /* Gegenseite noch nicht aktiv */
                continue;
            }
        }
        if (m < 2) {
            target = m + look - 2;
            goto run;
        }
        /* VICE meldet Fortschritt done+1, stempelt eine spaetere Aenderung
           des PET aber noch mit done (parallel-simlink.c, publish); daher
           gilt erst alles vor m - 1 als endgueltig */
        upto = m - 2;
        /* Aenderungen der anderen bis upto vormerken; sie wirken L spaeter */
        while (simlink_next_change(sl, slot, last_ext, upto, &tc)) {
            uint8_t d = 0, l = simlink_peek_others(sl, slot, tc, &d);
            /* bis zu einem AVR-Befehl ueber das Ziel hinaus ist unvermeidlich */
            if (tc + look + 1000000 < psdnode_now(node)) {
                warn_late++;
                if (warn_late <= 10 || warn_late % 1000 == 0) {
                    fprintf(stderr, "petsdsim: WARNUNG (%lu) Aenderung bei %.6f ms kommt erst bei %.6f ms an\n",
                            warn_late, tc / 1e9, psdnode_now(node) / 1e9);
                }
            }
            if (verbose > 2) {
                fprintf(stderr, "petsdsim: Aenderung bei %.3f ms: %02x/%02x\n", tc / 1e9, l, d);
            }
            cap_ext(tc + look, l, d);
            psdnode_bus_in(node, tc + look, l, d);
            q_l = l;
            q_d = d;
            last_ext = tc;
        }
        {
            /* Ein Eintrag genau bei der gemeldeten Fortschrittsgrenze kann
               nachtraeglich erscheinen (VICE stempelt mit done_ps); daher
               zusaetzlich den Stand bei upto vergleichen */
            uint8_t d = 0, l = simlink_peek_others(sl, slot, upto, &d);
            if (l != q_l || d != q_d) {
                warn_peek++;
                if (warn_peek <= 10 || warn_peek % 1000 == 0) {
                    fprintf(stderr, "petsdsim: WARNUNG (%lu) Zustand an der Grenze %.6f ms nur nachtraeglich gesehen (%02x/%02x, zuletzt %02x/%02x, last_ext %.6f, m %.6f)\n",
                            warn_peek, upto / 1e9, l, d, q_l, q_d, last_ext / 1e9, m / 1e9);
                }
                cap_ext(upto + look, l, d);
                psdnode_bus_in(node, upto + look, l, d);
                q_l = l;
                q_d = d;
            }
            last_ext = upto > last_ext ? upto : last_ext;
        }
        target = upto + look;
    run:
        s = psdnode_run_until(node, target, 0, &now);
        if (cap_on) {
            cap_flush(now);
            buscap_poll(now);
        }
        if (s == PSDNODE_HALTED || s == PSDNODE_CRASHED) {
            rc = 1;
            break;
        }
        done = now;
        simlink_progress(sl, slot, done + 1);
        if (verbose) {
            static uint64_t next_rep = 0;
            st.size = sizeof st;
            psdnode_get_state(node, &st);
            if (st.cycles >= next_rep) {
                fprintf(stderr, "petsdsim %10.3f ms: PC %05x SP %04x Bus %02x/%02x ext %02x/%02x %u Hz\n",
                        now / 1e9, st.pc, st.sp, st.bus_lines, st.bus_data, st.ext_lines, st.ext_data, st.hz);
                next_rep = st.cycles + st.hz / 4;
            }
        }
    }
    st.size = sizeof st;
    psdnode_get_state(node, &st);
    fprintf(stderr, "petsdsim: Gegenseite beendet, tiefster SP 0x%04x\n", st.min_sp);
    if (cap_on) {
        cap_flush(UINT64_MAX);
        buscap_close();
    }
    simlink_detach(sl, slot);
    simlink_close(sl, 0);
    psdnode_free(node);
    return rc;
}
