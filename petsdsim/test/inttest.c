/*
 * inttest.c - laesst test/intfw.elf in simavr laufen und prueft GPIOR0
 *
 *   inttest intfw.elf     alle vier Faelle muessen bestehen; Ausgang 0 = ok
 *
 * Prueft, ob das gelinkte simavr einen Interrupt ausloest, der bei schon
 * gesetztem Flag freigegeben wird (Fork MacGyver4B/simavr; simavr-master
 * und das simavr der Distribution scheitern an Fall 1-3).
 */
#include <stdio.h>
#include <string.h>

#include "sim_avr.h"
#include "sim_elf.h"

#define GPIOR0 0x3E
#define GPIOR1 0x4A

int main(int argc, char **argv)
{
    const char *elf = argv[argc - 1];
    elf_firmware_t fw;
    memset(&fw, 0, sizeof fw);
    if (argc < 2 || elf_read_firmware(elf, &fw)) {
        fprintf(stderr, "inttest: %s nicht lesbar\n", argc < 2 ? "?" : elf);
        return 2;
    }
    avr_t *avr = avr_make_mcu_by_name("atmega1284p");
    if (!avr)
        return 2;
    avr_init(avr);
    avr->frequency = 16000000;
    avr->log = 1;
    avr_load_firmware(avr, &fw);

    for (long i = 0; i < 200000 && avr->data[GPIOR1] != 0xA5; i++) {
        int st = avr_run(avr);
        if (st == cpu_Done || st == cpu_Crashed)
            break;
    }
    if (avr->data[GPIOR1] != 0xA5) {
        printf("inttest: Testfirmware nicht fertig geworden\n");
        return 1;
    }
    unsigned ok = avr->data[GPIOR0];
    static const char *name[] = { "INT0", "PCINT3", "TOV0", "Gegenprobe" };
    for (int b = 0; b < 4; b++)
        printf("  %-10s %s\n", name[b], ok & (1 << b) ? "ok" : "FEHLER");
    printf("inttest: %s\n", ok == 0xF ? "bestanden" : "NICHT bestanden (simavr ohne Korrektur?)");
    return ok == 0xF ? 0 : 1;
}
