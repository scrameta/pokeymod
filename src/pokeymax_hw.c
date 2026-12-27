/*
 * pokeymax_hw.c - PokeyMAX sample player hardware driver
 *
 * Key facts from VHDL (sample/top.vhdl, sample/channel.vhdl):
 *
 * TRIGGER: Any toggle of a channel's DMA bit causes syncreset, which
 *   resets the channel to start_addr on the next clock. To start a
 *   fresh sample: ensure DMA bit is 0, write all regs, then set DMA=1.
 *   To retrigger mid-play: toggle 1->0->1.
 *
 * REG_SAMCFG ($D293):
 *   bits [7:4] = bits8_reg (1=8-bit, resets to 1111)
 *   bits [3:0] = adpcm_reg (1=ADPCM)
 *   For 8-bit PCM: write 0xF0. NEVER write 0x00 (clears bits8 -> 4-bit mode).
 *
 * PERIOD: 12-bit. hw_period = amiga_period.
 *   (PokeyMAX ENABLE=PHI2~1.77MHz, but the pokeymax sample engine runs at 2x PHI2, Paula=3.55MHz)
 *
 * CHANSEL: write channel number 1-4 before addr/len/period/vol writes.
 *
 * IRQ ACT ($D292): write 0x00 to clear all, or write mask of bits to KEEP.
 */

#include <stdint.h>
#include "pokeymax.h"
#include "pokeymax_hw.h"

uint16_t pokeymax_ram_ptr = 0;
uint8_t pokeymax_samcfg_shadow = 0xF0;
uint8_t pokeymax_dma_shadow    = 0x00;
uint8_t pokeymax_irqen_shadow  = 0x00;
uint32_t POKEYMAX_RAM_SIZE;

uint8_t pokeymax_detect(void)
{
    uint8_t cap;

    if (PEEK(REG_CFGID) != 1u) return 0;

    POKE(REG_CFGUNLOCK, 0x3F);
    cap = PEEK(REG_CFG_CAP);
    POKE(REG_CFGUNLOCK, 0x00);

    if (!(cap & CAP_SAMPLE)) return 1;

    if (cap & CAP_SAMPLE_64K)
        POKEYMAX_RAM_SIZE = 65536U ;
    else
        POKEYMAX_RAM_SIZE = 43008U; 
    return 2;
}

void pokeymax_init(void)
{
    uint8_t ch;
    pokeymax_ram_ptr = 0;
    pokeymax_dma_shadow   = 0x00;
    pokeymax_irqen_shadow = 0x00;
    POKE(REG_DMA,    pokeymax_dma_shadow);
    POKE(REG_IRQEN,  pokeymax_irqen_shadow);
    POKE(REG_IRQACT, 0x00);
    /* bits8=1111 (8-bit mode), adpcm=0000 */
    pokeymax_samcfg_shadow = 0xF0;
    POKE(REG_SAMCFG, pokeymax_samcfg_shadow);
    POKE(REG_COVOX_CH1, 128);
    POKE(REG_COVOX_CH2, 128);
    POKE(REG_COVOX_CH3, 128);
    POKE(REG_COVOX_CH4, 128);
    /* A channel's counter runs, and takes sample RAM cycles, even while its DMA is off. The reset value 0 is the
     * worst, so give each the longest period: 1 ms. It matters while the copper loads samples. */
    for (ch = 1; ch <= 4u; ch++) {
        POKE(REG_CHANSEL, ch);
        POKE(REG_VOL,  0);
        POKE(REG_PERL, 0xFF);
        POKE(REG_PERH, 0x0F);
    }
}

uint16_t pokeymax_alloc(uint16_t bytes)
{
    uint16_t addr;
    if ((uint32_t)pokeymax_ram_ptr + bytes > (uint32_t)POKEYMAX_RAM_SIZE)
        return POKEYMAX_ALLOC_FAIL;
    addr = pokeymax_ram_ptr;
    pokeymax_ram_ptr += bytes;
    return addr;
}

/*
 * pokeymax_write_ram() - write bytes to PokeyMAX block RAM.
 * Samples are 8-bit signed per documentation. No bit manipulation needed.
 */
void pokeymax_write_ram(uint16_t addr, const uint8_t *data, uint16_t len)
{
    uint16_t i;
    POKE(REG_RAMADDRL, (unsigned char)(addr & 0xFF));
    POKE(REG_RAMADDRH, (unsigned char)(addr >> 8));
    for (i = 0; i < len; i++)
        POKE(REG_RAMDATAINC, data[i]);
}

void pokeymax_channel_setup(uint8_t chan, uint16_t addr, uint16_t len,
                             uint16_t period, uint8_t vol,
                             uint8_t mode_8bit, uint8_t mode_adpcm)
{
    unsigned char bit  = (unsigned char)(1u << (chan - 1u));
    unsigned char nbit = (unsigned char)(~bit & 0x0Fu);
    unsigned char cfg;

    POKE(REG_CHANSEL, chan);
    POKE(REG_ADDRL, (unsigned char)(addr & 0xFF));
    POKE(REG_ADDRH, (unsigned char)(addr >> 8));
    POKE(REG_LENL,  (unsigned char)((len-1u) & 0xFF));  /* doc: Length=L+H*256+1 */
    POKE(REG_LENH,  (unsigned char)((len-1u) >> 8));
    POKE(REG_PERL,  (unsigned char)(period & 0xFF));
    POKE(REG_PERH,  (unsigned char)((period >> 8) & 0x0Fu));
    POKE(REG_VOL,   (unsigned char)(vol & 0x3Fu));

    /* Update SAMCFG for this channel only (preserve other channels):
     * low nibble  bit(ch-1) = ADPCM enable for channel
     * high nibble bit(ch+3) = 8-bit mode for channel
     */
    /*
     * REG_SAMCFG is write-only on PokeyMAX RTL (no readback path in DO mux).
     * Reading it works in the Linux shim but returns undefined data on hardware,
     * which can randomly flip channels between 8-bit/4-bit/ADPCM modes.
     * Keep a software shadow and write that out instead of PEEK(REG_SAMCFG).
     */
    cfg = pokeymax_samcfg_shadow;
    cfg = (unsigned char)(cfg & (unsigned char)~bit);                  /* clear ADPCM bit */
    cfg = (unsigned char)(cfg & (unsigned char)~(unsigned char)(bit << 4u)); /* clear 8-bit bit */
    if (mode_adpcm) {
        cfg = (unsigned char)(cfg | bit);                              /* ADPCM=1, 8-bit=0 */
    } else {
        cfg = (unsigned char)(cfg | (unsigned char)(bit << 4u));       /* ADPCM=0, 8-bit=1 */
    }
    pokeymax_samcfg_shadow = cfg;
    POKE(REG_SAMCFG, pokeymax_samcfg_shadow);

    /*
     * IMPORTANT: a DMA bit toggle raises syncreset in PokeyMAX and can
     * generate an immediate irq_trigger pulse. Keep IRQ masked while we
     * do the 0->1 start edge, then clear any stale latch and unmask.
     *
     * If IRQ is enabled before the DMA edge, hardware can fire an instant
     * IRQ at note start; our loop handler then retriggers again, producing
     * audible "constant restart" artifacts on real hardware.
     */
    pokeymax_irqen_shadow = (unsigned char)(pokeymax_irqen_shadow & nbit);
    POKE(REG_IRQEN, pokeymax_irqen_shadow);

    /* Ensure DMA is off, then turn on -> clean 0->1 trigger */
    if (pokeymax_dma_shadow & bit) {
        pokeymax_dma_shadow = (unsigned char)(pokeymax_dma_shadow & nbit);
        POKE(REG_DMA, pokeymax_dma_shadow);
    }
    pokeymax_dma_shadow = (unsigned char)(pokeymax_dma_shadow | bit);
    POKE(REG_DMA, pokeymax_dma_shadow);

    /* Clear this channel's pending IRQ bit only, keep other channels */
    POKE(REG_IRQACT, nbit);

    /* Re-enable IRQ for this channel after start edge has completed */
    pokeymax_irqen_shadow = (unsigned char)(pokeymax_irqen_shadow | bit);
    POKE(REG_IRQEN, pokeymax_irqen_shadow);

    (void)mode_8bit;
}

/*
 * pokeymax_channel_preload() - pre-load addr/len for next auto-reload
 *
 * Writes the loop region address/length into the PokeyMAX registers
 * WITHOUT restarting DMA.  The hardware will auto-reload from these
 * registers when the current buffer ends (nextsample event).
 * Also clears the pending IRQ for this channel.
 */
void pokeymax_channel_preload(uint8_t chan, uint16_t addr, uint16_t len)
{
    unsigned char bit  = (unsigned char)(1u << (chan - 1u));
    unsigned char nbit = (unsigned char)(~bit & 0x0Fu);

    POKE(REG_CHANSEL, chan);
    POKE(REG_ADDRL, (unsigned char)(addr & 0xFF));
    POKE(REG_ADDRH, (unsigned char)(addr >> 8));
    POKE(REG_LENL,  (unsigned char)((len-1u) & 0xFF));
    POKE(REG_LENH,  (unsigned char)((len-1u) >> 8));

    /* Clear this channel's pending IRQ */
    POKE(REG_IRQACT, nbit);
}

void pokeymax_channel_set_period_vol(uint8_t chan, uint16_t period, uint8_t vol)
{
    POKE(REG_CHANSEL, chan);
    POKE(REG_PERL, (unsigned char)(period & 0xFF));
    POKE(REG_PERH, (unsigned char)((period >> 8) & 0x0Fu));
    POKE(REG_VOL,  (unsigned char)(vol & 0x3Fu));
}

void pokeymax_channel_stop(uint8_t chan)
{
    unsigned char bit  = (unsigned char)(1u << (chan - 1u));
    unsigned char nbit = (unsigned char)(~bit & 0x0Fu);
    pokeymax_dma_shadow   = (unsigned char)(pokeymax_dma_shadow & nbit);
    pokeymax_irqen_shadow = (unsigned char)(pokeymax_irqen_shadow & nbit);
    POKE(REG_DMA,   pokeymax_dma_shadow);
    POKE(REG_IRQEN, pokeymax_irqen_shadow);
}

void pokeymax_channel_dma_on(uint8_t chan)
{
    unsigned char bit = (unsigned char)(1u << (chan - 1u));
    if (!(pokeymax_dma_shadow & bit)) {
        pokeymax_dma_shadow = (unsigned char)(pokeymax_dma_shadow | bit);
        POKE(REG_DMA, pokeymax_dma_shadow);
    }
}

void pokeymax_irq_enable_all(void)
{
    pokeymax_irqen_shadow = 0x0Fu;
    POKE(REG_IRQEN, pokeymax_irqen_shadow);
}
