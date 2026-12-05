/*
 * nodefw.c - Testfirmware (ATmega1284P) fuer test/nodetest.c
 *
 * Schreibt zwei Zeilen in die Konsole ("hallo <n>" und "!image t<n>.d64",
 * n = Startzaehler im RAM, ueberlebt keinen Reset -> immer 0), wartet auf
 * ATN (PD2 low, vom Host ueber psdnode_bus_in) und zieht dann NDAC (PC6)
 * als Listener (TE = PC3 low) -> Busausgang aendert sich. Danach: Zeile
 * "atn" in die Konsole und Schleife.
 *
 * Mit -DTAG gibt die Firmware ihr Konsolenregister im ELF an
 * (AVR_MCU_SIMAVR_CONSOLE, GPIOR0) statt der festen Adresse 0xFF.
 */
#include <avr/io.h>
#include <stdint.h>

#ifdef TAG
#include "avr_mcu_section.h"
AVR_MCU_SIMAVR_CONSOLE(&GPIOR0);
#define CON GPIOR0
#else
#define CON (*(volatile uint8_t *)0xFF)
#endif

static void puts_con(const char *s)
{
    while (*s) CON = (uint8_t)*s++;
}

int main(void)
{
    puts_con("hallo 0\n!image t0.d64\n");
    DDRC &= (uint8_t)~(_BV(PC3));           /* TE: Listener (Eingang = 0) */
    PORTC &= (uint8_t)~(_BV(PC6));
    while (PIND & _BV(PD2))                  /* auf ATN low warten */
        ;
    DDRC |= _BV(PC6);                        /* NDAC ziehen */
    puts_con("atn\n");
    for (;;)                                 /* simavr: leere Schleife ohne sei = Ende */
        __asm__ volatile ("nop");
}
