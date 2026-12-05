/*
 * nodetest.c - prueft die Schnittstelle psdnode.h mit test/nodefw*.elf
 *
 *   nodetest nodefw.elf nodefw-tag.elf karte.img
 *
 * Geprueft: Konsole an fester Adresse und aus dem ELF (AVR_MCU_SIMAVR_CONSOLE),
 * Statuszeilen ('!'), bus_out beim Anlegen und bei Aenderung,
 * PSDNODE_STOP_ON_OUTPUT, bus_in mit t < now (DIAG bei verbose 2),
 * psdnode_reset (Firmware startet neu, Zeit laeuft weiter), zwei Knoten
 * im selben Prozess unabhaengig. Ausgang 0 = alles bestanden.
 */
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include "../psdnode.h"

typedef struct {
    const char *name;
    int n_hallo, n_image, n_atn, n_out, n_late;
    uint8_t lines;
    char image[64];
    uint64_t t_atn;
    int n_disp;
    char disp[512];
    psdnode_cursor_t cur;
} host_t;

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  FEHLER: " __VA_ARGS__); printf("\n"); } } while (0)

static void bus_out(void *ctx, uint64_t t, uint8_t lines, uint8_t data)
{
    host_t *h = ctx;
    (void)t; (void)data;
    h->n_out++;
    h->lines = lines;
}

static void logf_(void *ctx, uint64_t t, psdnode_log_kind_t k, const char *s)
{
    host_t *h = ctx;
    if (k == PSDNODE_LOG_CONSOLE && !strcmp(s, "hallo 0")) h->n_hallo++;
    else if (k == PSDNODE_LOG_CONSOLE && !strcmp(s, "atn")) { h->n_atn++; h->t_atn = t; }
    else if (k == PSDNODE_LOG_STATUS && !strncmp(s, "image ", 6)) {
        h->n_image++;
        snprintf(h->image, sizeof h->image, "%s", s + 6);
    } else if (k == PSDNODE_LOG_DIAG && strstr(s, "zu spaet")) h->n_late++;
}

static void disp_cur(void *ctx, uint64_t t, const char *lines, const psdnode_cursor_t *c)
{
    host_t *h = ctx;
    (void)t;
    h->n_disp++;
    snprintf(h->disp, sizeof h->disp, "%s", lines);
    h->cur = *c;
}

static psdnode_t *mk(host_t *h, const char *fw, const char *card, int verbose)
{
    psdnode_config_t c;
    char err[200];
    psdnode_t *n;
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.firmware = fw;
    c.card = card;
    c.card_present = 1;
    c.verbose = verbose;
    c.start_ps = 1000000;               /* 1 us: Zeitachse des Hosts */
    c.cb.ctx = h;
    c.cb.bus_out = bus_out;
    c.cb.log = logf_;
    if (verbose) {                      /* Knoten A: Bedienfeld mit Cursor */
        c.panel = 1;
        c.cb.display_cursor = disp_cur;
    } else {                            /* Knoten B: Host mit psdnode.h 1.0 */
        c.size = (uint32_t)(offsetof(psdnode_config_t, cb) + offsetof(psdnode_callbacks_t, display_cursor));
    }
    n = psdnode_new(&c, err, sizeof err);
    if (!n) printf("  psdnode_new: %s\n", err);
    else psdnode_bus_in(n, c.start_ps, 0, 0);     /* Bus frei, wie ein Host */
    return n;
}

#define MS 1000000000ULL

int main(int argc, char **argv)
{
    host_t a = { "A" }, b = { "B" };
    psdnode_t *na, *nb;
    uint64_t now;
    psdnode_status_t st;
    psdnode_state_t s;

    if (argc != 4) {
        fprintf(stderr, "usage: nodetest nodefw.elf nodefw-tag.elf karte.img\n");
        return 2;
    }
    printf("%s, Version %08x\n", psdnode_version_string(), psdnode_version());
    CHECK(psdnode_version() >> 16 == PSDNODE_VERSION_MAJOR, "Hauptversion");

    na = mk(&a, argv[1], argv[3], 2);
    nb = mk(&b, argv[2], argv[3], 0);
    if (!na || !nb) return 1;
    CHECK(a.n_out == 1 && b.n_out == 1, "bus_out beim Anlegen (A %d, B %d)", a.n_out, b.n_out);
    CHECK(psdnode_now(na) == 1000000, "Startzeit");

    /* 1 ms rechnen: Konsole beider Knoten */
    psdnode_run_until(na, 1 * MS, 0, &now);
    psdnode_run_until(nb, 1 * MS, 0, NULL);
    CHECK(now >= 1 * MS && now < 1 * MS + 500000, "run_until-Zeit %llu", (unsigned long long)now);
    CHECK(a.n_hallo == 1 && a.n_image == 1 && !strcmp(a.image, "t0.d64"),
          "Konsole feste Adresse (hallo %d, image %d '%s')", a.n_hallo, a.n_image, a.image);
    CHECK(b.n_hallo == 1 && b.n_image == 1, "Konsole aus dem ELF (hallo %d, image %d)", b.n_hallo, b.n_image);
    psdnode_run_until(na, 2 * MS, 0, NULL);      /* Bedienfeld: je ms */
    CHECK(a.n_disp >= 1 && a.disp[0] == 'A' && a.cur.row == 1 && a.cur.col == 5 && a.cur.line && a.cur.blink,
          "display_cursor (n %d, '%c', Zeile %d Spalte %d, C %d B %d)", a.n_disp, a.disp[0],
          a.cur.row, a.cur.col, a.cur.line, a.cur.blink);

    int n_disp_vor = a.n_disp;
    /* ATN fuer A ab 2,5 ms: STOP_ON_OUTPUT muss nach dem NDAC-Ziehen zurueckkehren */
    psdnode_bus_in(na, 2500 * 1000000ULL, PSDNODE_IEEE_ATN, 0);
    st = psdnode_run_until(na, 3 * MS, PSDNODE_STOP_ON_OUTPUT, &now);
    CHECK(st == PSDNODE_OUTPUT, "STOP_ON_OUTPUT (Status %d)", st);
    CHECK((a.lines & PSDNODE_IEEE_NDAC) && now >= 2500 * 1000000ULL && now < 2510 * 1000000ULL,
          "NDAC nach ATN (Leitungen %02x, Zeit %.3f us)", a.lines, now / 1e6);
    CHECK(b.n_atn == 0 && !(b.lines & PSDNODE_IEEE_NDAC), "B unberuehrt");

    psdnode_run_until(na, 3500 * 1000000ULL, 0, NULL);
    CHECK(a.n_disp == n_disp_vor + 1 && a.disp[0] == 'A' && !a.cur.line && !a.cur.blink,
          "display_cursor bei reiner Cursoraenderung (n %d -> %d, C %d B %d)", n_disp_vor, a.n_disp,
          a.cur.line, a.cur.blink);
    CHECK(b.n_disp == 0, "B (1.0-Konfiguration) ohne Anzeige-Rueckruf");

    /* B hinkt: Eingang in der Vergangenheit -> sofort, ohne Meldung (verbose 0) */
    psdnode_run_until(nb, 2 * MS, 0, NULL);
    psdnode_bus_in(nb, 1 * MS, PSDNODE_IEEE_ATN, 0);
    psdnode_run_until(nb, 2 * MS + 10000000ULL, 0, NULL);
    CHECK(b.n_atn == 1, "B: verspaeteter Eingang sofort angelegt");
    /* A mit verbose 2: Verspaetung wird gemeldet */
    psdnode_bus_in(na, 1 * MS, 0, 0);
    CHECK(a.n_late == 1, "A: Verspaetung als DIAG (%d)", a.n_late);

    /* Reset von A bei 4 ms: Firmware neu, Zeit laeuft weiter */
    psdnode_reset(na, 4 * MS);
    CHECK(psdnode_now(na) >= 4 * MS, "Zeit nach Reset");
    psdnode_bus_in(na, psdnode_now(na), PSDNODE_IEEE_ATN, 0);   /* ATN bleibt low */
    psdnode_run_until(na, 5 * MS, 0, &now);
    CHECK(a.n_hallo == 2 && a.n_image == 2, "Firmware nach Reset neu gestartet (hallo %d)", a.n_hallo);
    CHECK(a.n_atn == 2, "nach Reset ATN wieder erkannt (%d)", a.n_atn);
    s.size = sizeof s;
    psdnode_get_state(na, &s);
    CHECK(s.hz == 16000000 && s.cycles > 70000, "Zustand (hz %u, Takte %llu)", s.hz, (unsigned long long)s.cycles);
    CHECK(b.n_hallo == 1, "B vom Reset von A unberuehrt");

    psdnode_free(na);
    psdnode_free(nb);
    printf("nodetest: %s\n", fails ? "NICHT bestanden" : "bestanden");
    return fails ? 1 : 0;
}
