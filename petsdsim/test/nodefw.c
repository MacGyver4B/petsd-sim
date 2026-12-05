/*
 * nodefw.c - Testfirmware (ATmega1284P) fuer test/nodetest.c
 *
 * Schreibt zwei Zeilen in die Konsole ("hallo <n>" und "!image t<n>.d64",
 * n = Startzaehler im RAM, ueberlebt keinen Reset -> immer 0), wartet auf
 * ATN (PD2 low, vom Host ueber psdnode_bus_in) und zieht dann NDAC (PC6)
 * als Listener (TE = PC3 low) -> Busausgang aendert sich. Danach: Zeile
 * "atn" in die Konsole und Schleife.
 *
 * LCD (4 Bit, PB0-3 DB4-7, PD3 RS, PD4 E): "A" in Zeile 1, Cursor auf
 * Zeile 2 Spalte 6 mit Unterstrich und Blinken; nach ATN nur den Cursor
 * aus (Text gleich) - fuer display_cursor.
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

static void lcd_nib(uint8_t rs, uint8_t nib)
{
    PORTB = (uint8_t)((PORTB & 0xf0) | (nib & 0x0f));
    if (rs) PORTD |= _BV(PD3); else PORTD &= (uint8_t)~_BV(PD3);
    PORTD |= _BV(PD4);
    PORTD &= (uint8_t)~_BV(PD4);            /* fallende Flanke uebernimmt */
}

static void lcd_byte(uint8_t rs, uint8_t v)
{
    lcd_nib(rs, v >> 4);
    lcd_nib(rs, v & 15);
}

static void puts_con(const char *s)
{
    while (*s) CON = (uint8_t)*s++;
}

int main(void)
{
    puts_con("hallo 0\n!image t0.d64\n");
    DDRB |= 0x0f;
    DDRD |= _BV(PD3) | _BV(PD4);
    lcd_nib(0, 3); lcd_nib(0, 3); lcd_nib(0, 3); lcd_nib(0, 2);   /* 4 Bit */
    lcd_byte(0, 0x28);
    lcd_byte(0, 0x0c);                       /* an, ohne Cursor */
    lcd_byte(0, 0x01);                       /* loeschen */
    lcd_byte(1, 'A');
    lcd_byte(0, 0xc5);                       /* Zeile 2, Spalte 6 */
    lcd_byte(0, 0x0f);                       /* Cursor: Unterstrich + Blinken */
    DDRC &= (uint8_t)~(_BV(PC3));           /* TE: Listener (Eingang = 0) */
    PORTC &= (uint8_t)~(_BV(PC6));
    while (PIND & _BV(PD2))                  /* auf ATN low warten */
        ;
    DDRC |= _BV(PC6);                        /* NDAC ziehen */
    lcd_byte(0, 0x0c);                       /* nur den Cursor aus */
    puts_con("atn\n");
    for (;;)                                 /* simavr: leere Schleife ohne sei = Ende */
        __asm__ volatile ("nop");
}
