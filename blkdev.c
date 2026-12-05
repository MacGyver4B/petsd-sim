/* blkdev.c - SD-Karte als Datei oder Laufwerk (512-Byte-Bloecke), siehe blkdev.h
 *
 * Offsets sind 64 Bit (stdio mit long war unter Windows auf 2 GB begrenzt).
 *
 * Schreibpuffer: Geschriebene Bloecke sammeln sich im Speicher und gehen
 * gebuendelt (aufsteigend sortiert, zusammenhaengende Laeufe in einem
 * Zugriff) hinaus, sobald 0,3 s Echtzeit lang nichts mehr geschrieben
 * wurde, der Puffer voll ist oder beim Schliessen. Ein USB-Stick ist bei
 * einzelnen 512-Byte-Schreibzugriffen sehr langsam (er schreibt intern
 * jedesmal einen ganzen Loeschblock); FAT und Verzeichnis werden ausserdem
 * mehrfach geschrieben und gehen so nur einmal hinaus. Gelesen wird aus dem
 * Puffer, wenn der Block dort liegt.
 *
 * Vorauslesen: Ein Block, der nicht im Puffer liegt, wird zusammen mit den
 * folgenden 63 gelesen (32 KB in einem Zugriff). Unter Windows puffert das
 * Betriebssystem beim direkten Laufwerkszugriff nichts; die FAT-Suche nach
 * freien Clustern liest sonst Tausende Sektoren einzeln ueber USB.
 *
 * Ein gezogener Stick gilt erst als entfernt, wenn er dreimal in Folge
 * (1,5 s) weder die Zustandsabfrage beantwortet noch Sektor 0 liefert;
 * einzelne Lese-/Schreibfehler werden nur gemeldet.
 *
 * Unter Windows verlangt ein Laufwerk (\\.\PhysicalDriveN) Zugriffe in
 * ganzen Sektoren aus ausgerichteten Puffern. Schreiben auf ein Laufwerk
 * gelingt nur, wenn Windows das Volume nicht mehr benutzt - das sperrt
 * petsd-sim.py vor dem Start.
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "blkdev.h"

#define RUN_MAX     2048            /* Bloecke je Schreibzugriff (1 MB) */
#define CACHE_SLOTS 8192            /* Hash-Plaetze (Zweierpotenz) */
#define CACHE_MAX   4096            /* gepufferte Bloecke (2 MB), dann leeren */
#define IDLE_MS     300             /* so lange Ruhe, dann leeren */
#define RA_BLOCKS   64              /* Vorauslesen: 32 KB je Lesezugriff */

struct blkdev {
    const char *prefix;
    int told_r, told_w;
    int is_dev;             /* Laufwerk statt Datei */
    int gone;               /* Laufwerk entfernt (endgueltig) */
    uint8_t *rbuf;          /* RUN_MAX * 512, auf 4096 ausgerichtet */
    uint8_t *ra_buf;        /* RA_BLOCKS * 512, ausgerichtet */
    uint8_t *probe;         /* 512, ausgerichtet */
    uint64_t ra_start, ra_n;            /* Bloecke im Vorlesepuffer */
    uint64_t total_blocks;
    uint64_t c_blk[CACHE_SLOTS];
    uint8_t c_used[CACHE_SLOTS];
    int idx[CACHE_SLOTS];
    uint8_t *c_data;
    int c_count;
    uint64_t last_write_ms, next_check;
    int fails;
#ifdef _WIN32
    void *h;                /* HANDLE */
#else
    int fd;
#endif
};

static void set_gone(blkdev_t *b)
{
    if (!b->gone) {
        b->gone = 1;
        fprintf(stderr, "%s: Karte entfernt (Laufwerk antwortet nicht mehr) - "
                "zum Wiedereinbinden die Simulation neu starten\n", b->prefix);
        if (b->c_count) {
            fprintf(stderr, "%s: %d gepufferte Bloecke nicht mehr geschrieben\n", b->prefix, b->c_count);
        }
        memset(b->c_used, 0, sizeof b->c_used);
        b->c_count = 0;
    }
}

#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <malloc.h>

static void *amalloc(size_t n) { return _aligned_malloc(n, 4096); }
static void afree(void *p) { _aligned_free(p); }

static uint64_t now_ms(void) { return GetTickCount64(); }

static void werr(blkdev_t *b, const char *what, DWORD e)
{
    char msg[256];
    msg[0] = 0;
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, e, 0,
                   msg, sizeof msg, NULL);
    msg[strcspn(msg, "\r\n")] = 0;
    fprintf(stderr, "%s: %s: Fehler %lu (%s)\n", b->prefix, what, (unsigned long)e, msg);
}

static int sys_open(blkdev_t *b, const char *path, uint64_t *blocks)
{
    LARGE_INTEGER sz;
    GET_LENGTH_INFORMATION li;
    DWORD n;
    HANDLE h;

    b->h = INVALID_HANDLE_VALUE;
    h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        werr(b, path, GetLastError());
        return -1;
    }
    if (GetFileSizeEx(h, &sz)) {
        *blocks = (uint64_t)sz.QuadPart / 512;
    } else if (DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &li, sizeof li, &n, NULL)) {
        *blocks = (uint64_t)li.Length.QuadPart / 512;
        b->is_dev = 1;
    } else {
        werr(b, path, GetLastError());
        CloseHandle(h);
        return -1;
    }
    b->h = h;
    return 0;
}

/* buf muss auf 4096 ausgerichtet sein */
static int raw_rw(blkdev_t *b, uint64_t blk, uint8_t *buf, unsigned n, int wr)
{
    OVERLAPPED ov;
    DWORD got = 0, len = n * 512;
    BOOL ok;

    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)(blk * 512);
    ov.OffsetHigh = (DWORD)((blk * 512) >> 32);
    ok = wr ? WriteFile((HANDLE)b->h, buf, len, &got, &ov) : ReadFile((HANDLE)b->h, buf, len, &got, &ov);
    if (!ok || got != len) {
        DWORD e = GetLastError();
        int *told = wr ? &b->told_w : &b->told_r;
        if (!*told) {
            char what[64];
            snprintf(what, sizeof what, "%s Block %llu", wr ? "Schreiben" : "Lesen",
                     (unsigned long long)blk);
            werr(b, what, e);
            *told = 1;
        }
        return -1;
    }
    return 0;
}

static int dev_check(blkdev_t *b)
{
    DWORD n;
    return DeviceIoControl((HANDLE)b->h, IOCTL_STORAGE_CHECK_VERIFY2, NULL, 0, NULL, 0, &n, NULL) ? 0 : -1;
}

static void sys_close(blkdev_t *b)
{
    if (b->h != INVALID_HANDLE_VALUE) {
        FlushFileBuffers((HANDLE)b->h);
        CloseHandle((HANDLE)b->h);
        b->h = INVALID_HANDLE_VALUE;
    }
}

#else  /* POSIX */
#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/ioctl.h>
#include <linux/fs.h>
#endif

static void *amalloc(size_t n)
{
    void *p = NULL;
    return posix_memalign(&p, 4096, n) ? NULL : p;
}
static void afree(void *p) { free(p); }

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static int sys_open(blkdev_t *b, const char *path, uint64_t *blocks)
{
    off_t end;
    struct stat st;

    b->fd = open(path, O_RDWR);
    if (b->fd < 0) {
        fprintf(stderr, "%s: %s: %s\n", b->prefix, path, strerror(errno));
        return -1;
    }
    end = lseek(b->fd, 0, SEEK_END);     /* auch fuer Blockgeraete unter Linux */
    if (end <= 0) {
        fprintf(stderr, "%s: %s: Groesse nicht ermittelbar\n", b->prefix, path);
        close(b->fd);
        b->fd = -1;
        return -1;
    }
    *blocks = (uint64_t)end / 512;
    b->is_dev = fstat(b->fd, &st) == 0 && S_ISBLK(st.st_mode);
    return 0;
}

static int raw_rw(blkdev_t *b, uint64_t blk, uint8_t *buf, unsigned n, int wr)
{
    size_t len = (size_t)n * 512;
    ssize_t r = wr ? pwrite(b->fd, buf, len, (off_t)(blk * 512)) : pread(b->fd, buf, len, (off_t)(blk * 512));
    if (r != (ssize_t)len) {
        int *told = wr ? &b->told_w : &b->told_r;
        if (!*told) {
            fprintf(stderr, "%s: %s Block %llu: %s\n", b->prefix, wr ? "Schreiben" : "Lesen",
                    (unsigned long long)blk, strerror(errno));
            *told = 1;
        }
        return -1;
    }
    return 0;
}

static int dev_check(blkdev_t *b)
{
#ifdef __linux__
    uint64_t sz = 0;
    if (ioctl(b->fd, BLKGETSIZE64, &sz) != 0 || sz == 0) return -1;
#else
    (void)b;
#endif
    return 0;
}

static void sys_close(blkdev_t *b)
{
    if (b->fd >= 0) {
        fsync(b->fd);
        close(b->fd);
        b->fd = -1;
    }
}
#endif

/* ----------------------------- Schreibpuffer ----------------------------- */

static int slot_of(blkdev_t *b, uint64_t blk, int insert)
{
    unsigned i = (unsigned)((blk * 2654435761u) & (CACHE_SLOTS - 1));
    while (b->c_used[i]) {
        if (b->c_blk[i] == blk) return (int)i;
        i = (i + 1) & (CACHE_SLOTS - 1);
    }
    if (!insert) return -1;
    b->c_used[i] = 1;
    b->c_blk[i] = blk;
    b->c_count++;
    return (int)i;
}

/* Einfuegesortierung der Plaetze nach Blocknummer (qsort hat keinen
   Kontextzeiger); hoechstens CACHE_MAX Eintraege, fast immer wenige */
static void sort_idx(blkdev_t *b, int n)
{
    int i, j;
    for (i = 1; i < n; i++) {
        int v = b->idx[i];
        uint64_t k = b->c_blk[v];
        for (j = i; j > 0 && b->c_blk[b->idx[j - 1]] > k; j--)
            b->idx[j] = b->idx[j - 1];
        b->idx[j] = v;
    }
}

static void flush(blkdev_t *b)
{
    int n = 0, i, j;

    if (!b->c_count) return;
    for (i = 0; i < CACHE_SLOTS; i++)
        if (b->c_used[i]) b->idx[n++] = i;
    sort_idx(b, n);
    for (i = 0; i < n && !b->gone; i = j) {
        uint64_t start = b->c_blk[b->idx[i]];
        for (j = i; j < n && j - i < RUN_MAX && b->c_blk[b->idx[j]] == start + (uint64_t)(j - i); j++)
            memcpy(b->rbuf + (size_t)(j - i) * 512, b->c_data + (size_t)b->idx[j] * 512, 512);
        raw_rw(b, start, b->rbuf, (unsigned)(j - i), 1);
    }
    memset(b->c_used, 0, sizeof b->c_used);
    b->c_count = 0;
    /* Der Vorlesepuffer kann Bloecke enthalten, die beim Vorlesen noch
       ungeschrieben im Schreibpuffer lagen (also mit altem Inhalt von der
       Karte gelesen wurden). Bisher deckte der Schreibpuffer sie ab; nach dem
       Leeren wuerde der alte Inhalt sichtbar. Daher verwerfen. */
    b->ra_n = 0;
}

/* ------------------------- Schnittstelle (Instanz) ------------------------- */

blkdev_t *blkdev_open(const char *path, uint64_t *blocks, const char *prefix)
{
    blkdev_t *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->prefix = prefix ? prefix : "blkdev";
#ifdef _WIN32
    b->h = INVALID_HANDLE_VALUE;
#else
    b->fd = -1;
#endif
    b->c_data = malloc((size_t)CACHE_SLOTS * 512);
    b->rbuf = amalloc((size_t)RUN_MAX * 512);
    b->ra_buf = amalloc((size_t)RA_BLOCKS * 512);
    b->probe = amalloc(512);
    if (!b->c_data || !b->rbuf || !b->ra_buf || !b->probe) {
        fprintf(stderr, "%s: kein Speicher fuer die Puffer\n", b->prefix);
        blkdev_close(b);
        return NULL;
    }
    if (sys_open(b, path, blocks)) {
        blkdev_close(b);
        return NULL;
    }
    b->total_blocks = *blocks;
    return b;
}

int blkdev_read(blkdev_t *b, uint64_t blk, uint8_t *d)
{
    int s;
    if (b->gone) return -1;
    if ((s = slot_of(b, blk, 0)) >= 0) {
        memcpy(d, b->c_data + (size_t)s * 512, 512);
        return 0;
    }
    if (blk >= b->ra_start && blk < b->ra_start + b->ra_n) {
        memcpy(d, b->ra_buf + (size_t)(blk - b->ra_start) * 512, 512);
        return 0;
    }
    {
        uint64_t n = b->total_blocks > blk ? b->total_blocks - blk : 1;
        if (n > RA_BLOCKS) n = RA_BLOCKS;
        b->ra_n = 0;
        if (raw_rw(b, blk, b->ra_buf, (unsigned)n, 0)) {
            if (n == 1 || raw_rw(b, blk, b->ra_buf, 1, 0)) return -1;   /* Ende/Fehler: einzeln */
            n = 1;
        }
        b->ra_start = blk;
        b->ra_n = n;
    }
    memcpy(d, b->ra_buf, 512);
    return 0;
}

int blkdev_write(blkdev_t *b, uint64_t blk, const uint8_t *d)
{
    int s;
    if (b->gone) return -1;
    if (b->c_count >= CACHE_MAX && slot_of(b, blk, 0) < 0) flush(b);
    s = slot_of(b, blk, 1);
    memcpy(b->c_data + (size_t)s * 512, d, 512);
    if (blk >= b->ra_start && blk < b->ra_start + b->ra_n)        /* Vorlesepuffer aktuell halten */
        memcpy(b->ra_buf + (size_t)(blk - b->ra_start) * 512, d, 512);
    b->last_write_ms = now_ms();
    return 0;
}

int blkdev_present(blkdev_t *b)
{
    uint64_t t;

    if (b->gone) return 0;
    if (!b->c_count && !b->is_dev) return 1;
    t = now_ms();
    if (b->c_count && t - b->last_write_ms >= IDLE_MS) flush(b);
    if (b->is_dev && t >= b->next_check) {
        /* erst nach drei Fehlschlaegen in Folge (1,5 s) als gezogen werten:
           ein ausgelasteter Stick antwortet auch mal nicht */
        b->next_check = t + 500;
        if (dev_check(b) == 0) {
            b->fails = 0;
        } else {
            /* Abfrage gescheitert (Windows beantwortet sie bei einem
               ausgelasteten Stick nicht immer): mit einem echten Lesezugriff
               gegenpruefen - ein vorhandener Stick liefert den Sektor */
            b->fails = raw_rw(b, 0, b->probe, 1, 0) ? b->fails + 1 : 0;
        }
        if (b->fails >= 3) set_gone(b);
    }
    return !b->gone;
}

void blkdev_close(blkdev_t *b)
{
    if (!b) return;
    flush(b);
    sys_close(b);
    free(b->c_data);
    afree(b->rbuf);
    afree(b->ra_buf);
    afree(b->probe);
    free(b);
}

/* ------------------ alte Schnittstelle (eine Karte je Prozess) ------------------ */

static blkdev_t *dflt;
static const char *dflt_prefix = "blkdev";

void blk_set_prefix(const char *p) { dflt_prefix = p; if (dflt) dflt->prefix = p; }

int blk_open(const char *path, uint64_t *blocks)
{
    dflt = blkdev_open(path, blocks, dflt_prefix);
    return dflt ? 0 : -1;
}

int blk_read(uint64_t blk, uint8_t *d) { return dflt ? blkdev_read(dflt, blk, d) : -1; }
int blk_write(uint64_t blk, const uint8_t *d) { return dflt ? blkdev_write(dflt, blk, d) : -1; }
int blk_present(void) { return dflt ? blkdev_present(dflt) : 0; }
void blk_close(void) { blkdev_close(dflt); dflt = NULL; }
