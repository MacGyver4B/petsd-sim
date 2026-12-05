/* blkdev.h - SD-Karte als Datei oder Laufwerk (512-Byte-Bloecke)
 *
 * Gemeinsam fuer petsdsim und psd2sim. Ein Pfad ist entweder eine
 * Abbilddatei oder ein ganzes Laufwerk (Linux /dev/sdX, Windows
 * \\.\PhysicalDriveN). Die Auswahl und Sicherheitspruefung eines
 * Laufwerks macht petsd-sim.py; hier wird nur gelesen und geschrieben.
 */
#ifndef BLKDEV_H
#define BLKDEV_H

#include <stdint.h>

/* Instanz-Schnittstelle (mehrere Karten je Prozess, z. B. psdnode) */
typedef struct blkdev blkdev_t;
/* NULL bei Fehler (gemeldet mit prefix); blocks = Anzahl 512-Byte-Bloecke */
blkdev_t *blkdev_open(const char *path, uint64_t *blocks, const char *prefix);
int  blkdev_read(blkdev_t *b, uint64_t blk, uint8_t *d);
int  blkdev_write(blkdev_t *b, uint64_t blk, const uint8_t *d);
int  blkdev_present(blkdev_t *b);   /* wie blk_present */
void blkdev_close(blkdev_t *b);

/* Alte Schnittstelle: eine Karte je Prozess (psd2sim/sdmodel.c) */
/* 0 = ok; blocks = Anzahl 512-Byte-Bloecke */
int  blk_open(const char *path, uint64_t *blocks);
/* 0 = ok; bei Fehlern wird einmal je Art gemeldet (prefix: Programmname) */
int  blk_read(uint64_t blk, uint8_t *d);
int  blk_write(uint64_t blk, const uint8_t *d);
void blk_close(void);
/* Leert ausserdem den Schreibpuffer nach 0,3 s Ruhe - regelmaessig aufrufen.
   1 = Karte da. Ein Laufwerk (USB-Stick) gilt als entfernt, sobald es nicht
   mehr antwortet; geprueft hoechstens alle 0,5 s Echtzeit, endgueltig (zum
   Wiedereinbinden die Simulation neu starten). Abbilddateien sind immer da. */
int  blk_present(void);
void blk_set_prefix(const char *p);

#endif
