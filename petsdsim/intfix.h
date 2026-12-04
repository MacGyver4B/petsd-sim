/*
 * intfix.h - Interrupt, der bei schon gesetztem Flag freigegeben wird
 *
 * Echter AVR: Das Flag (INTF0, PCIFx, TOVx, ...) wird auch bei gesperrtem
 * Interrupt gesetzt; wird der Interrupt danach freigegeben, springt der AVR
 * sofort in die Routine. simavr (1.8 und master bis 2026-11) reiht einen
 * Interrupt nur ein, wenn er im Moment des Ausloesens freigegeben ist; ein
 * spaeteres Freigeben bei gesetztem Flag loest nichts aus.
 *
 * intfix_install() haengt sich an alle Freigabe-Register (EIMSK, PCICR,
 * TIMSKn, ...) und holt das nach: nach jedem Schreiben wird jeder Vektor,
 * der jetzt freigegeben ist, dessen Flag steht und der nicht wartet,
 * ausgeloest. Gilt fuer alle Vektoren, nicht nur INT0.
 */
#ifndef INTFIX_H
#define INTFIX_H

#include "sim_avr.h"

/* nach avr_init() und nach allen eigenen avr_register_io_write() auf diese
   Register, vor dem ersten avr_run(); liefert die Zahl der Register */
int intfix_install(avr_t *avr);

#endif
