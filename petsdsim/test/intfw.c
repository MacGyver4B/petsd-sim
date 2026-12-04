/*
 * intfw.c - Testfirmware (ATmega1284P) fuer simavr: Interrupt freigeben,
 * waehrend das Flag schon steht, muss sofort ausloesen (Datenblatt).
 *
 * Ergebnis in GPIOR0, ein Bit je bestandenem Fall, GPIOR1 = 0xA5 am Ende:
 *   Bit 0  INT0   Flanke bei EIMSK=0, dann EIMSK=1   -> Routine laeuft
 *   Bit 1  PCINT3 Flanke bei PCICR=0, dann PCIE3     -> Routine laeuft
 *   Bit 2  TOV0   Ueberlauf bei TIMSK0=0, dann TOIE0 -> Routine laeuft
 *   Bit 3  INT0   Flag vorher geloescht, dann EIMSK=1 -> Routine laeuft NICHT
 * Gebaut mit: avr-gcc -mmcu=atmega1284p -Os -o intfw.elf intfw.c
 */
#include <avr/io.h>
#include <avr/interrupt.h>

static volatile uint8_t n_int0, n_pc3, n_tov0;

ISR(INT0_vect)       { n_int0++; }
ISR(PCINT3_vect)     { n_pc3++; }
ISR(TIMER0_OVF_vect) { n_tov0++; }

static void wait(uint8_t n) { while (n--) __asm__ volatile ("nop"); }

int main(void)
{
    uint8_t ok = 0;

    /* PD2 = INT0 = PCINT26 als Ausgang: die Firmware erzeugt die Flanken selbst */
    PORTD |= _BV(PD2);
    DDRD  |= _BV(PD2);
    EICRA = _BV(ISC01);                 /* INT0 fallende Flanke */
    PCMSK3 = _BV(PCINT26);
    sei();

    /* 1: INT0 */
    EIMSK = 0;
    EIFR = _BV(INTF0);
    PORTD &= ~_BV(PD2);                 /* Flanke, INT0 gesperrt */
    wait(10);
    if (n_int0 == 0 && (EIFR & _BV(INTF0))) {
        EIMSK = _BV(INT0);
        wait(4);
        if (n_int0 == 1) ok |= 1;
    }
    EIMSK = 0;
    PORTD |= _BV(PD2);

    /* 2: PCINT3 */
    PCICR = 0;
    PCIFR = _BV(PCIF3);
    PORTD &= ~_BV(PD2);
    wait(10);
    if (n_pc3 == 0 && (PCIFR & _BV(PCIF3))) {
        PCICR = _BV(PCIE3);
        wait(4);
        if (n_pc3 == 1) ok |= 2;
    }
    PCICR = 0;
    PORTD |= _BV(PD2);

    /* 3: Timer0-Ueberlauf */
    TIMSK0 = 0;
    TCNT0 = 0;
    TIFR0 = _BV(TOV0);
    TCCR0B = _BV(CS00);                 /* Takt/1, Ueberlauf nach 256 Takten */
    wait(200);
    TCCR0B = 0;
    if (n_tov0 == 0 && (TIFR0 & _BV(TOV0))) {
        TIMSK0 = _BV(TOIE0);
        wait(4);
        if (n_tov0 == 1) ok |= 4;
    }
    TIMSK0 = 0;

    /* 4: Gegenprobe - Flag geloescht, Freigabe darf nichts ausloesen */
    EIFR = _BV(INTF0);
    PORTD &= ~_BV(PD2);
    wait(10);
    EIFR = _BV(INTF0);
    {
        uint8_t before = n_int0;
        EIMSK = _BV(INT0);
        wait(20);
        if (n_int0 == before) ok |= 8;
    }
    EIMSK = 0;

    GPIOR0 = ok;
    GPIOR1 = 0xA5;
    cli();
    for (;;)
        ;
}
