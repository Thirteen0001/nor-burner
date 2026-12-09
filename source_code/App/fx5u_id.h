#ifndef FX5U_ID_H
#define FX5U_ID_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * FX5U-CPU LFQFP176 (schematic target R5F564MLDDFC).
 * Host control (same nets as TSOP CE1/CE2/RESET, but MCU mode pins here):
 *   BOOT  = PG6  -> MD/FINED (via 0ohm R5), low = boot
 *   UB    = PG7  -> PC7/UB   (via 0ohm R6), low = SCI boot
 *   RESET = PG11 -> RES#     (via 0ohm R8)
 *   PD8 USART3_TX -> PF2/RXD1, PD9 USART3_RX <- PF0/TXD1
 * silicon_id_ok is 1 after the SCI boot device-type packet is accepted.
 */

typedef enum {
	FX5U_ID_RESULT_OK = 0,     /* control sequence completed; see flags */
	FX5U_ID_RESULT_FAIL        /* GPIO / unexpected hard failure */
} fx5u_id_result_t;

typedef struct {
	fx5u_id_result_t result;
	uint8_t boot_driven;   /* last driven BOOT level 0/1 */
	uint8_t ub_driven;
	uint8_t reset_driven;  /* 0=asserted (RES# low) */
	uint8_t boot_readback; /* IDR while driven */
	uint8_t ub_readback;
	uint8_t reset_readback;
	uint8_t md_float;      /* unused by the SCI path */
	uint8_t fine_attempted;/* unused by the SCI path */
	uint8_t fine_response; /* unused by the SCI path */
	uint8_t silicon_id_ok; /* 1 when SCI device type was read */
	char    reason[80];
} fx5u_id_info_t;

void Fx5uId_InitPins(void);
fx5u_id_result_t Fx5uId_Probe(fx5u_id_info_t *out);
const fx5u_id_info_t *Fx5uId_Last(void);

#ifdef __cplusplus
}
#endif

#endif /* FX5U_ID_H */
