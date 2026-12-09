#include "session.h"
#include <stdint.h>
#include "board_id.h"
#include "nor_id.h"
#include "fx5u_id.h"
#include "iqr_id.h"
#define IQR_EEID_ONESHOT  0
#include "led_status.h"
#include "usb_cmd.h"
#include "iqr_pin.h"
#include "flash_bus.h"
#include "main.h"
#include "queue.h"
#include "task.h"
#include <stdio.h>

static QueueHandle_t s_cmd_q;
static volatile session_state_t s_state = SESSION_ST_SAFE;

void Session_Init(void)
{
	s_cmd_q = xQueueCreate(4, sizeof(session_msg_t));
	IqrPin_Init();
	s_state = SESSION_ST_SAFE;
	BoardId_Init();
}

BaseType_t Session_PostMsg(const session_msg_t *msg)
{
	if (s_cmd_q == NULL || msg == NULL) {
		return pdFAIL;
	}
	return xQueueSend(s_cmd_q, msg, 0);
}

BaseType_t Session_PostCmd(session_cmd_t cmd)
{
	session_msg_t msg;
	msg.cmd = cmd;
	msg.slot = 0u;
	msg.net_id = 0xFFu;
	msg.level = 0u;
	return Session_PostMsg(&msg);
}

session_state_t Session_GetState(void)
{
	return s_state;
}

static void do_flash_probe(uint8_t eeprom_ok)
{
	nor_id_info_t nor;

	UsbCmd_Log("session: NOR ID probe begin");
	LedStatus_PostEvent(LED_EVT_BUSY);

	if (NorId_Probe(&nor) == NOR_ID_RESULT_OK) {
		printf("[session] FLASH OK manuf=0x%04X device=0x%04X CE%u size=%lu erase=%lu (%s)\r\n",
			nor.manuf, nor.device, (unsigned)nor.ce_used,
			(unsigned long)nor.size_bytes, (unsigned long)nor.erase_bytes, nor.reason);
		UsbCmd_Log("session: FLASH ID OK");
		/* Identify-only: do not run NorId_RunVerifyTest (erase/program). */
		if (eeprom_ok) {
			LedStatus_PostEvent(LED_EVT_IDLE);
		} else if (BoardId_IsPresent()) {
			LedStatus_PostEvent(LED_EVT_ID_FAIL);
		} else {
			LedStatus_PostEvent(LED_EVT_ID_ABSENT);
		}
	} else {
		printf("[session] FLASH FAIL: %s\r\n", nor.reason);
		printf("[session] FLASH detail manuf=0x%04X device=0x%04X CFI=%04X %04X %04X CE%u\r\n",
			nor.manuf, nor.device, nor.cfi_q, nor.cfi_r, nor.cfi_y,
			(unsigned)nor.ce_used);
		UsbCmd_Log("session: FLASH ID FAIL");
		LedStatus_PostEvent(LED_EVT_ID_FAIL);
	}
	FlashBus_DeselectAll();
	HAL_GPIO_WritePin(GPIOG, GPIO_PIN_9 | GPIO_PIN_11, GPIO_PIN_SET);
}

static void do_iqr_probe(uint8_t eeprom_ok)
{
	iqr_id_info_t iqr;
	uint8_t i;

	UsbCmd_Log("session: IQ-R/Q Flash ID begin (identify only)");
	LedStatus_PostEvent(LED_EVT_BUSY);

	if (IqrId_Probe(&iqr) == IQR_ID_RESULT_OK) {
		printf("[session] IQR FLASH OK present=%u first_ce=%u (%s)\r\n",
			(unsigned)iqr.present_count, (unsigned)iqr.first_ce, iqr.reason);
		for (i = 0; i < IQR_SLOT_COUNT; i++) {
			printf("[session] IQR CE%u present=%u manuf=0x%04X device=0x%04X ext=0x%04X rev=0x%04X CFI=%04X %04X %04X size=%lu erase=%lu wb=%u name=%s (%s)\r\n",
				(unsigned)iqr.slot[i].ce, (unsigned)iqr.slot[i].present,
				iqr.slot[i].manuf, iqr.slot[i].device,
				iqr.slot[i].device_ext, iqr.slot[i].device_rev,
				iqr.slot[i].cfi_q, iqr.slot[i].cfi_r, iqr.slot[i].cfi_y,
				(unsigned long)iqr.slot[i].size_bytes,
				(unsigned long)iqr.slot[i].erase_bytes,
				(unsigned)iqr.slot[i].write_buffer_bytes,
				iqr.slot[i].name, iqr.slot[i].reason);
		}
		UsbCmd_Log("session: IQR FLASH ID OK");
		if (eeprom_ok) {
			LedStatus_PostEvent(LED_EVT_IDLE);
		} else if (BoardId_IsPresent()) {
			LedStatus_PostEvent(LED_EVT_ID_FAIL);
		} else {
			LedStatus_PostEvent(LED_EVT_ID_ABSENT);
		}
	} else {
		printf("[session] IQR FLASH FAIL: %s\r\n", iqr.reason);
		for (i = 0; i < IQR_SLOT_COUNT; i++) {
			printf("[session] IQR CE%u manuf=0x%04X device=0x%04X ext=0x%04X CFI=%04X %04X %04X (%s)\r\n",
				(unsigned)iqr.slot[i].ce, iqr.slot[i].manuf, iqr.slot[i].device,
				iqr.slot[i].device_ext, iqr.slot[i].cfi_q, iqr.slot[i].cfi_r,
				iqr.slot[i].cfi_y, iqr.slot[i].reason);
		}
		UsbCmd_Log("session: IQR FLASH ID FAIL");
		LedStatus_PostEvent(LED_EVT_ID_FAIL);
	}
}

static void do_fx5u_probe(uint8_t eeprom_ok)
{
	fx5u_id_info_t fx;

	/* PG6/PG7/PD8/PD9 belong to FX5U, not to the NOR FSMC. */
	NorId_ReleaseBus();

	UsbCmd_Log("session: FX5U CTRL probe begin (skip NOR)");
	LedStatus_PostEvent(LED_EVT_BUSY);

	if (Fx5uId_Probe(&fx) == FX5U_ID_RESULT_OK) {
		printf("[session] FX5U CTRL OK sci=%u (%s)\r\n",
			(unsigned)fx.silicon_id_ok, fx.reason);
		if (fx.silicon_id_ok != 0U) {
			UsbCmd_Log("session: FX5U CTRL OK, SCI ID");
		} else {
			UsbCmd_Log("session: FX5U CTRL OK, SCI no ID");
		}
	} else {
		printf("[session] FX5U CTRL FAIL: %s\r\n", fx.reason);
		UsbCmd_Log("session: FX5U CTRL FAIL");
	}

	/* LED policy: valid->green; unknown-but-present->blink red; absent handled by caller */
	if (eeprom_ok) {
		LedStatus_PostEvent(LED_EVT_IDLE);
	} else if (BoardId_IsPresent()) {
		LedStatus_PostEvent(LED_EVT_ID_FAIL);
	} else {
		LedStatus_PostEvent(LED_EVT_ID_ABSENT);
	}
}

static void do_probe(void)
{
	board_id_info_t info;
	board_id_result_t eeprom_st;
	uint8_t eeprom_ok;
	uint16_t profile;

	s_state = SESSION_ST_PROBE;
	UsbCmd_Log("session: probe begin (EEPROM then board profile)");

		eeprom_st = BoardId_Probe(&info);
#if IQR_EEID_ONESHOT
	/*
	 * Authorized one-shot: program blank/invalid EEPROM of the inserted
	 * IQ-R/Q board with profile 0x0003. Never overwrite a valid record.
	 */
	if (eeprom_st == BOARD_ID_RESULT_OK && (info.blank || !info.valid)) {
		static const uint8_t s_iqr_desc[16] = {
			0x42, 0x52, 0x44, 0x31,
			0x00, 0x03,
			0x01,
			0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x2F, 0xB8
		};
		int wrc = BoardId_WriteDesc(s_iqr_desc);
		printf("[session] IQR EEID oneshot rc=%d\r\n", wrc);
		eeprom_st = BoardId_Probe(&info);
	} else if (eeprom_st == BOARD_ID_RESULT_OK && info.valid &&
		info.board_id != BOARD_PROFILE_IQR_Q) {
		printf("[session] IQR EEID oneshot skipped, existing valid id=0x%04X\r\n",
			(unsigned)info.board_id);
	}
#endif

	/* eeprom_ok = programmable / 璇嗗埆鎴愬姛 only */
	eeprom_ok = (eeprom_st == BOARD_ID_RESULT_OK && info.valid && !info.blank) ? 1U : 0U;
	profile = info.board_id;

	switch (eeprom_st) {
	case BOARD_ID_RESULT_OK:
		/* Chip present: stop wait-insert UI (ARMED). LED: green if valid, blink-red if unknown. */
		s_state = SESSION_ST_ARMED;
		if (eeprom_ok) {
			LedStatus_PostEvent(LED_EVT_ID_OK);
			printf("[session] EEPROM VALID id=0x%04X (%s)\r\n",
				info.board_id, info.reason);
			UsbCmd_Log("session: id VALID, armed");
		} else {
			LedStatus_PostEvent(LED_EVT_ID_FAIL);
			printf("[session] EEPROM UNKNOWN blank=%u (%s)\r\n",
				(unsigned)info.blank, info.reason);
			UsbCmd_Log("session: id UNKNOWN, armed(UI)");
		}
		break;
	case BOARD_ID_RESULT_ERROR:
		LedStatus_PostEvent(LED_EVT_ID_FAIL);
		s_state = SESSION_ST_SAFE;
		printf("[session] EEPROM ERROR: %s\r\n", info.reason);
		UsbCmd_Log("session: id ERROR");
		break;
	case BOARD_ID_RESULT_ABSENT:
	default:
		LedStatus_PostEvent(LED_EVT_ID_ABSENT);
		s_state = SESSION_ST_SAFE;
		printf("[session] EEPROM ABSENT: %s\r\n", info.reason);
		UsbCmd_Log("session: id ABSENT");
		break;
	}

	vTaskDelay(pdMS_TO_TICKS(100));

	/*
	 * Profile routing (critical on FX5U):
	 *  - TSOP48_56 -> NOR Autoselect
	 *  - FX5U_CPU  -> FX5U control/FINE sniff only (PG6/7/11 = BOOT/UB/RESET)
	 *  - IQR_Q     -> same FSMC NOR read/erase/program path as TSOP48/56
	 *  - UNKNOWN / blank / EEPROM fail -> FX5U-safe path (never NOR Autoselect:
	 *    those pins are MCU control on FX5U board)
	 */
	if (eeprom_ok && profile == BOARD_PROFILE_TSOP48_56) {
		do_flash_probe(eeprom_ok);
	} else if (eeprom_ok && profile == BOARD_PROFILE_FX5U_CPU) {
		do_fx5u_probe(eeprom_ok);
	} else if (eeprom_ok && profile == BOARD_PROFILE_IQR_Q) {
		printf("[session] IQR FSMC probe CE1-CE5\r\n");
		do_flash_probe(eeprom_ok);
	} else {
		printf("[session] profile=0x%04X -> FX5U-safe probe (skip NOR Autoselect)\r\n",
			(unsigned)profile);
		do_fx5u_probe(eeprom_ok);
	}

	if (eeprom_st == BOARD_ID_RESULT_OK && Session_GetState() != SESSION_ST_SAFE) {
		s_state = SESSION_ST_ARMED;
	}
}

static void do_program_demo(void)
{
	if (s_state != SESSION_ST_ARMED) {
		UsbCmd_Log("session: program ignored (not armed)");
		return;
	}

	s_state = SESSION_ST_BUSY;
	LedStatus_PostEvent(LED_EVT_BUSY);
	UsbCmd_Log("session: BUSY demo programming...");
	vTaskDelay(pdMS_TO_TICKS(2000));
	LedStatus_PostEvent(LED_EVT_IDLE);
	s_state = SESSION_ST_ARMED;
	UsbCmd_Log("session: demo done, idle green");
}

static void after_safe_state(void)
{
	if (BoardId_IsPresent()) {
		s_state = SESSION_ST_ARMED;
	} else {
		s_state = SESSION_ST_SAFE;
	}
}

void Session_Task(void *arg)
{
	session_msg_t msg;
	uint8_t present;
	iqr_pin_rc_t prc;

	(void)arg;
	vTaskDelay(pdMS_TO_TICKS(300));
	do_probe();

	for (;;) {
		IqrPin_OnTimeoutCheck();
		if (IqrPin_IsManual() == 0u && s_state == SESSION_ST_MANUAL) {
			after_safe_state();
		}
		if (xQueueReceive(s_cmd_q, &msg, pdMS_TO_TICKS(200)) == pdTRUE) {
			switch (msg.cmd) {
			case SESSION_CMD_PROBE:
				if (IqrPin_IsManual() != 0u) {
					(void)IqrPin_SafeRelease();
					IqrPin_PrintResult(IQR_PIN_OK, "SAFE", 0xFFu, 0u);
				}
				do_probe();
				break;
			case SESSION_CMD_PROGRAM_DEMO:
				do_program_demo();
				break;
			case SESSION_CMD_ABORT:
				(void)IqrPin_SafeRelease();
				LedStatus_PostEvent(LED_EVT_ID_ABSENT);
				s_state = SESSION_ST_SAFE;
				UsbCmd_Log("session: abort -> SAFE");
				break;
			case SESSION_CMD_PIN_SAFE:
				prc = IqrPin_SafeRelease();
				IqrPin_PrintResult(prc, "SAFE", 0xFFu, 0u);
				after_safe_state();
				break;
			case SESSION_CMD_PIN_SET:
				prc = IqrPin_Set(msg.net_id, msg.level);
				IqrPin_PrintResult(prc, "SET", msg.net_id, msg.level);
				if (prc == IQR_PIN_OK) {
					s_state = SESSION_ST_MANUAL;
				}
				break;
			case SESSION_CMD_PIN_HOLD:
				prc = IqrPin_HoldCe(msg.slot);
				IqrPin_PrintResult(prc, "HOLD",
					(msg.slot >= 1u && msg.slot <= 5u) ? (uint8_t)(msg.slot - 1u) : 0xFFu, 0u);
				if (prc == IQR_PIN_OK) {
					s_state = SESSION_ST_MANUAL;
				}
				break;
			case SESSION_CMD_PIN_ID:
				prc = IqrPin_IdentifySlot(msg.slot);
				if (prc != IQR_PIN_OK) {
					IqrPin_PrintResult(prc, "ID", 0xFFu, 0u);
				} else {
					IqrPin_PrintResult(IQR_PIN_OK, "ID", 0xFFu, 0u);
					s_state = SESSION_ST_MANUAL;
				}
				break;
			case SESSION_CMD_PIN_KEEP:
				IqrPin_Kick();
				break;
			case SESSION_CMD_PIN_STAT:
				IqrPin_Kick();
				IqrPin_PrintStatus();
				break;
			default:
				break;
			}
			continue;
		}

		/*
		 * Hotplug poll (quiet ACK @0x50):
		 *  - ARMED/BUSY + EEPROM gone  -> SAFE  (unplug: UI resumes wait-insert)
		 *  - SAFE + EEPROM present     -> full probe (plug: arm / stop anim)
		 * Skip while PROBE (do_probe owns state).
		 */
		if (s_state == SESSION_ST_PROBE || IqrPin_IsManual() != 0u || s_state == SESSION_ST_MANUAL) {
			continue;
		}
		present = BoardId_IsPresent();
		if ((s_state == SESSION_ST_ARMED || s_state == SESSION_ST_BUSY) && !present) {
			s_state = SESSION_ST_SAFE;
			LedStatus_PostEvent(LED_EVT_ID_ABSENT);
			UsbCmd_Log("session: unplug -> SAFE");
		} else if (s_state == SESSION_ST_SAFE && present) {
			UsbCmd_Log("session: plug detected -> probe");
			do_probe();
		}
	}
}

