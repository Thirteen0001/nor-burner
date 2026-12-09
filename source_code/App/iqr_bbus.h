#ifndef IQR_BBUS_H
#define IQR_BBUS_H

#include <stdint.h>

/* GPIO bit-bang of the 16-bit NOR bus. Command writes (CFI / Autoselect /
 * Reset) only. Takes OE#/WE#/NE1/A/DQ out of FSMC AF; caller must use
 * IqrBbus_Leave() which calls FlashBus_InitFsmc() to restore the bus.
 * Session_Task only.
 */
void IqrBbus_Enter(void);
void IqrBbus_Leave(void);
void IqrBbus_SetNe1(uint8_t high);
uint16_t IqrBbus_ReadWord(uint32_t word_address);
void IqrBbus_WriteWord(uint32_t word_address, uint16_t value);
void IqrBbus_SampleAddr(uint32_t word_address, uint32_t *odr_f, uint32_t *idr_f);
/* Same command write, but CE# on ce_pin is the strobe and WE# stays low. */
void IqrBbus_WriteWordCe(uint32_t word_address, uint16_t value, uint32_t ce_pin);
uint16_t IqrBbus_LastMidDq(void);
void IqrBbus_LastMid(uint8_t *oe, uint8_t *we, uint8_t *ne, uint8_t *rst,
                     uint32_t *idr_d, uint32_t *idr_e, uint32_t *idr_g);

/* Mid-cycle (OE# low) snapshot of GPIOD/GPIOE for DQ diagnostics.
 * d[8]/e[8] = MODER, AFR[0], AFR[1], OTYPER, PUPDR, IDR, ODR, LCKR.
 */
void IqrBbus_LastDqRegs(uint32_t d[8], uint32_t e[8], uint16_t *dq);

/* Mid-write snapshots taken while WE# is low and DQ is still driven.
 * Arm only for a brief occupied/vacant pair. Only command opcodes
 * 0x00AA / 0x0055 / 0x0090 / 0x0098 are stored (cap 4).
 */
typedef struct {
    uint32_t word_address;
    uint32_t pin_addr;
    uint16_t value;
    uint16_t dq_odr;
    uint16_t dq_idr;
    uint32_t idr_d;
    uint32_t idr_e;
    uint32_t idr_f;
    uint32_t idr_g;
    uint32_t idr_c;
    uint32_t odr_f;
    uint32_t moder_f;
    uint8_t oe;
    uint8_t we;
    uint8_t ne;
    uint8_t rst;
    uint8_t ce_low;
} IqrBbus_WrSnap;

void IqrBbus_ClearWriteSnaps(void);
void IqrBbus_ArmWriteSnap(uint8_t on);
uint8_t IqrBbus_WriteSnapCount(void);
void IqrBbus_WriteSnapAt(uint8_t index, IqrBbus_WrSnap *out);

#endif
