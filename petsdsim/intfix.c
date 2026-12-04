/*
 * intfix.c - Interrupt, der bei schon gesetztem Flag freigegeben wird
 * (Erklaerung in intfix.h)
 */
#include <stdint.h>
#include <string.h>

#include "sim_avr.h"
#include "sim_io.h"
#include "sim_interrupts.h"
#include "sim_regbit.h"

#include "intfix.h"

#define INTFIX_MAX 32

static struct intfix_reg {
    avr_io_addr_t addr;     /* Datenadresse des Freigabe-Registers */
    avr_io_write_t orig;    /* vorhandener Schreib-Haken (Peripherie) oder NULL */
    void *orig_param;
} regs[INTFIX_MAX];
static int nregs;

/* Flag-Register (EIFR, ...), fuer die simavr keinen Schreib-Haken hat:
   dort speichert simavr den geschriebenen Wert, eine 1 setzt das Flag also,
   statt es zu loeschen. Echter AVR: 1 loescht, 0 laesst stehen. */
static avr_io_addr_t flagregs[INTFIX_MAX];
static int nflagregs;

static void intfix_flag_write(avr_t *avr, avr_io_addr_t addr, uint8_t v, void *param)
{
    (void)param;
    uint8_t old = avr->data[addr], flagmask = 0;
    avr_int_table_p t = &avr->interrupts;
    for (int i = 0; i < t->vector_count; i++) {
        avr_int_vector_t *vec = t->vector[i];
        if (vec->raised.reg != addr)
            continue;
        uint8_t m = vec->raised.mask << vec->raised.bit;
        flagmask |= m;
        if ((v & m) && (old & m))
            avr_clear_interrupt(avr, vec);   /* Flag weg, wartet nicht mehr */
    }
    avr->data[addr] = (old & flagmask & ~v) | (v & ~flagmask);
}

static void intfix_write(avr_t *avr, avr_io_addr_t addr, uint8_t v, void *param)
{
    struct intfix_reg *r = param;

    if (r->orig) {
        r->orig(avr, addr, v, r->orig_param);
    } else {
        /* wie _avr_set_r() ohne Haken */
        avr_io_addr_t io = AVR_DATA_TO_IO(addr);
        avr->data[addr] = v;
        if (avr->io[io].irq) {
            avr_raise_irq(avr->io[io].irq + AVR_IOMEM_IRQ_ALL, v);
            for (int i = 0; i < 8; i++)
                avr_raise_irq(avr->io[io].irq + i, (v >> i) & 1);
        }
    }
    avr_int_table_p t = &avr->interrupts;
    for (int i = 0; i < t->vector_count; i++) {
        avr_int_vector_t *vec = t->vector[i];
        if (vec->enable.reg != addr || !vec->raised.reg || vec->pending)
            continue;
        if (avr_regbit_get(avr, vec->enable) && avr_regbit_get(avr, vec->raised))
            avr_raise_interrupt(avr, vec);
    }
}

int intfix_install(avr_t *avr)
{
    avr_int_table_p t = &avr->interrupts;

    nregs = 0;
    nflagregs = 0;
    for (int i = 0; i < t->vector_count; i++) {
        avr_int_vector_t *vec = t->vector[i];
        avr_io_addr_t a = vec->enable.reg;
        int seen = 0;
        if (!a || !vec->raised.reg)
            continue;
        for (int k = 0; k < nregs; k++)
            seen |= regs[k].addr == a;
        if (seen || nregs == INTFIX_MAX)
            continue;
        /* den vorhandenen Haken umschliessen statt avr_register_io_write():
           simavr hat nur 4 Plaetze fuer gemeinsam genutzte Register */
        avr_io_addr_t io = AVR_DATA_TO_IO(a);
        regs[nregs].addr = a;
        regs[nregs].orig = avr->io[io].w.c;
        regs[nregs].orig_param = avr->io[io].w.param;
        avr->io[io].w.c = intfix_write;
        avr->io[io].w.param = &regs[nregs];
        nregs++;
    }
    for (int i = 0; i < t->vector_count; i++) {
        avr_io_addr_t a = t->vector[i]->raised.reg;
        int seen = 0;
        if (!a || avr->io[AVR_DATA_TO_IO(a)].w.c)
            continue;           /* hat schon einen Haken der Peripherie */
        for (int k = 0; k < nflagregs; k++)
            seen |= flagregs[k] == a;
        for (int k = 0; k < nregs; k++)
            seen |= regs[k].addr == a;  /* Flag und Freigabe in einem Register */
        if (seen || nflagregs == INTFIX_MAX)
            continue;
        flagregs[nflagregs++] = a;
        avr->io[AVR_DATA_TO_IO(a)].w.c = intfix_flag_write;
        avr->io[AVR_DATA_TO_IO(a)].w.param = NULL;
    }
    return nregs + nflagregs;
}
