#include "usb_cmd.h"
#include "usart.h"
#include "session.h"
#include "bp_board.h"
#include "iqr_pin.h"
#include "usbd_cdc_if.h"
#include "led_status.h"
#include "board_id.h"
#include "FreeRTOS.h"
#include "task.h"
#include <stdio.h>
#include <string.h>

/* TSOP48/56 descriptor: BRD1 + profile 0x0001 + ver1 + CRC 0xE9DF */
static const uint8_t s_eeid_tsop[16] = {
	0x42, 0x52, 0x44, 0x31,
	0x00, 0x01,
	0x01,
	0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0xE9, 0xDF
};

/* IQ-R / Q series: BRD1 + profile 0x0003 + ver1 + CRC 0x2FB8 */
static const uint8_t s_eeid_iqr[16] = {
	0x42, 0x52, 0x44, 0x31,
	0x00, 0x03,
	0x01,
	0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x2F, 0xB8
};

void UsbCmd_Init(void)
{
}

void UsbCmd_Log(const char *msg)
{
	if (msg == NULL) {
		return;
	}
	printf("[usb] %s\r\n", msg);
}

static int icmp(const char *a, const char *b)
{
	unsigned i = 0u;
	char ca;
	char cb;
	if (a == 0 || b == 0) {
		return 0;
	}
	for (;;) {
		ca = a[i];
		cb = b[i];
		if (ca >= 'a' && ca <= 'z') {
			ca = (char)(ca - 32);
		}
		if (cb >= 'a' && cb <= 'z') {
			cb = (char)(cb - 32);
		}
		if (ca != cb) {
			return 0;
		}
		if (ca == 0) {
			return 1;
		}
		i++;
	}
}

static void skip_tok(char **p, char *out, unsigned maxn)
{
	unsigned n = 0u;
	char *s = *p;
	out[0] = 0;
	while (*s == ' ' || *s == '	') {
		s++;
	}
	while (*s != 0 && *s != ' ' && *s != '	' && (n + 1u) < maxn) {
		out[n++] = *s++;
	}
	out[n] = 0;
	while (*s == ' ' || *s == '	') {
		s++;
	}
	*p = s;
}

static uint8_t parse_slot(const char *s)
{
	int id;
	if (s == 0 || s[0] == 0) {
		return 0u;
	}
	if (s[0] >= '1' && s[0] <= '5' && s[1] == 0) {
		return (uint8_t)(s[0] - '0');
	}
	id = IqrPin_Lookup(s);
	if (id >= 0 && id <= 4) {
		return (uint8_t)(id + 1);
	}
	return 0u;
}

static int parse_level(const char *s, uint8_t *level)
{
	if (s == 0 || level == 0) {
		return 0;
	}
	if (icmp(s, "H") || icmp(s, "HIGH") || icmp(s, "1")) {
		*level = 1u;
		return 1;
	}
	if (icmp(s, "L") || icmp(s, "LOW") || icmp(s, "0")) {
		*level = 0u;
		return 1;
	}
	return 0;
}

static void post_simple(session_cmd_t cmd)
{
	(void)Session_PostCmd(cmd);
}

static void post_msg(session_cmd_t cmd, uint8_t slot, uint8_t net_id, uint8_t level)
{
	session_msg_t msg;
	msg.cmd = cmd;
	msg.slot = slot;
	msg.net_id = net_id;
	msg.level = level;
	(void)Session_PostMsg(&msg);
}

static void handle_line(char *line)
{
	char *p;
	char cmd[16];
	char a1[16];
	char a2[16];
	int id;
	uint8_t slot;
	uint8_t level;
	int rc;
	board_id_info_t info;
	uint8_t i;

	if (line[0] == 0) {
		return;
	}
	p = line;
	skip_tok(&p, cmd, (unsigned)sizeof(cmd));
	skip_tok(&p, a1, (unsigned)sizeof(a1));
	skip_tok(&p, a2, (unsigned)sizeof(a2));

	if (icmp(cmd, "SAFE") || icmp(cmd, "RELEASE") || icmp(cmd, "CERELEASE") || icmp(cmd, "RESTORE")) {
		post_simple(SESSION_CMD_PIN_SAFE);
		return;
	}
	if (icmp(cmd, "HOLD") || icmp(cmd, "CEHOLD") || icmp(cmd, "HOLDCE")) {
		slot = parse_slot(a1);
		if (slot == 0u) {
			IqrPin_PrintResult(IQR_PIN_ERR_SLOT, "HOLD", 0xFFu, 0u);
			return;
		}
		post_msg(SESSION_CMD_PIN_HOLD, slot, 0xFFu, 0u);
		return;
	}
	if (icmp(cmd, "PIN") || icmp(cmd, "SET")) {
		id = IqrPin_Lookup(a1);
		if (id == -2) {
			IqrPin_PrintResult(IQR_PIN_ERR_WP_HW, "SET", 0xFFu, 0u);
			return;
		}
		if (id < 0) {
			IqrPin_PrintResult(IQR_PIN_ERR_NAME, "SET", 0xFFu, 0u);
			return;
		}
		if (parse_level(a2, &level) == 0) {
			IqrPin_PrintResult(IQR_PIN_ERR_ARG, "SET", 0xFFu, 0u);
			return;
		}
		post_msg(SESSION_CMD_PIN_SET, 0u, (uint8_t)id, level);
		return;
	}
	if (icmp(cmd, "STAT") || icmp(cmd, "CESTAT") || icmp(cmd, "PINST") || icmp(cmd, "STATUS")) {
		post_simple(SESSION_CMD_PIN_STAT);
		return;
	}
	if (icmp(cmd, "KEEP") || icmp(cmd, "CEKEEP") || icmp(cmd, "KEEPALIVE")) {
		post_simple(SESSION_CMD_PIN_KEEP);
		return;
	}
	if (icmp(cmd, "ID") || icmp(cmd, "CEID") || icmp(cmd, "IDENTIFY")) {
		slot = parse_slot(a1);
		if (slot == 0u) {
			IqrPin_PrintResult(IQR_PIN_ERR_SLOT, "ID", 0xFFu, 0u);
			return;
		}
		post_msg(SESSION_CMD_PIN_ID, slot, 0xFFu, 0u);
		return;
	}
	if (icmp(cmd, "PROBE")) {
		(void)Session_PostCmd(SESSION_CMD_PROBE);
		UsbCmd_Log("PROBE posted");
		return;
	}
	if (icmp(cmd, "EEID_IQR")) {
		UsbCmd_Log("EEID_IQR: write IQ-R/Q descriptor to 24C02@0x50");
		rc = BoardId_WriteDesc(s_eeid_iqr);
		if (rc != 0) {
			printf("[usb] EEID_IQR write FAIL rc=%d\r\n", rc);
			UsbCmd_Log("EEID_IQR FAIL");
			return;
		}
		UsbCmd_Log("EEID_IQR write+verify OK, re-probe");
		(void)BoardId_Probe(&info);
		printf("[usb] EEID_IQR probe valid=%u blank=%u id=0x%04X raw:",
			(unsigned)info.valid, (unsigned)info.blank, (unsigned)info.board_id);
		for (i = 0u; i < 16u; i++) {
			printf(" %02X", info.raw[i]);
		}
		printf("\r\n");
		(void)Session_PostCmd(SESSION_CMD_PROBE);
		return;
	}
	if (icmp(cmd, "EEID") || icmp(cmd, "EEID_TSOP")) {
		UsbCmd_Log("EEID: write TSOP descriptor to 24C02@0x50");
		rc = BoardId_WriteDesc(s_eeid_tsop);
		if (rc != 0) {
			printf("[usb] EEID write FAIL rc=%d\r\n", rc);
			UsbCmd_Log("EEID FAIL");
			return;
		}
		UsbCmd_Log("EEID write+verify OK, re-probe");
		(void)BoardId_Probe(&info);
		printf("[usb] EEID probe valid=%u blank=%u id=0x%04X raw:",
			(unsigned)info.valid, (unsigned)info.blank, (unsigned)info.board_id);
		for (i = 0u; i < 16u; i++) {
			printf(" %02X", info.raw[i]);
		}
		printf("\r\n");
		(void)Session_PostCmd(SESSION_CMD_PROBE);
		return;
	}
	printf("[usb] unknown cmd: %s\r\n", line);
}

static void feed_char(char *line, uint8_t *pos, uint8_t ch)
{
	if (ch == (uint8_t)'\r' || ch == (uint8_t)'\n') {
		if (*pos > 0u) {
			line[*pos] = 0;
			handle_line(line);
			*pos = 0u;
		}
	} else if (*pos < 79u) {
		line[*pos] = (char)ch;
		*pos = (uint8_t)(*pos + 1u);
	} else {
		*pos = 0u;
	}
}

void UsbCmd_OnTextByte(uint8_t ch)
{
	static char line[80];
	static uint8_t pos;
	feed_char(line, &pos, ch);
}

void UsbCmd_Task(void *arg)
{
	uint8_t batch[64];
	uint8_t ch;
	int cdc_ch;
	uint32_t n;
	TickType_t last_status = xTaskGetTickCount();
	(void)arg;
	BpBoard_Init();
	UsbCmd_Log("usb_cmd online (CDC VCP + USART1 115200; BP1 read/erase/write)");
	for (;;) {
		UsbCdc_PollTx();
		if (UsbCdc_TakeNeedSafe() != 0) {
			(void)Session_PostCmd(SESSION_CMD_PIN_SAFE);
		}
		n = 0;
		if (HAL_UART_Receive(&huart1, &ch, 1, 0) == HAL_OK && n < sizeof(batch)) {
			batch[n++] = ch;
		}
		cdc_ch = UsbCdc_GetChar();
		while (cdc_ch >= 0 && n < sizeof(batch)) {
			batch[n++] = (uint8_t)cdc_ch;
			cdc_ch = UsbCdc_GetChar();
		}
		UsbCdc_ArmRx();
		if (n != 0U) {
			BpBoard_Feed(batch, n);
		}
		BpBoard_Tick();
		if (!BpBoard_IsBusy() && (xTaskGetTickCount() - last_status) >= pdMS_TO_TICKS(2000)) {
			last_status = xTaskGetTickCount();
			printf("[usb] status: session=%d led_mode=%d manual=%u cdc=%d\r\n",
				(int)Session_GetState(),
				(int)LedStatus_GetMode(),
				(unsigned)IqrPin_IsManual(),
				UsbCdc_IsConfigured());
		}
		UsbCdc_PollTx();
		vTaskDelay(pdMS_TO_TICKS(1));
	}
}
