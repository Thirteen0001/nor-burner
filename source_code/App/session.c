#include "session.h"
#include "board_id.h"
#include "led_status.h"
#include "usb_cmd.h"
#include "queue.h"
#include "task.h"

static QueueHandle_t s_cmd_q;
static volatile session_state_t s_state = SESSION_ST_SAFE;

void Session_Init(void)
{
	s_cmd_q = xQueueCreate(4, sizeof(session_cmd_t));
	s_state = SESSION_ST_SAFE;
	BoardId_Init();
}

BaseType_t Session_PostCmd(session_cmd_t cmd)
{
	if (s_cmd_q == NULL) {
		return pdFAIL;
	}
	return xQueueSend(s_cmd_q, &cmd, 0);
}

session_state_t Session_GetState(void)
{
	return s_state;
}

static void do_probe(void)
{
	board_id_info_t info;

	s_state = SESSION_ST_PROBE;
	UsbCmd_Log("session: probe begin");

	switch (BoardId_Probe(&info)) {
	case BOARD_ID_RESULT_OK:
		LedStatus_PostEvent(LED_EVT_ID_OK);
		s_state = SESSION_ST_ARMED;
		UsbCmd_Log("session: id OK, armed");
		break;
	case BOARD_ID_RESULT_ERROR:
		LedStatus_PostEvent(LED_EVT_ID_FAIL);
		s_state = SESSION_ST_SAFE;
		UsbCmd_Log("session: id ERROR");
		break;
	case BOARD_ID_RESULT_ABSENT:
	default:
		LedStatus_PostEvent(LED_EVT_ID_ABSENT);
		s_state = SESSION_ST_SAFE;
		UsbCmd_Log("session: id ABSENT (stub/default)");
		break;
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

void Session_Task(void *arg)
{
	session_cmd_t cmd;

	(void)arg;
	/* Initial probe after boot */
	vTaskDelay(pdMS_TO_TICKS(200));
	do_probe();

	for (;;) {
		if (xQueueReceive(s_cmd_q, &cmd, pdMS_TO_TICKS(1000)) == pdTRUE) {
			switch (cmd) {
			case SESSION_CMD_PROBE:
				do_probe();
				break;
			case SESSION_CMD_PROGRAM_DEMO:
				do_program_demo();
				break;
			case SESSION_CMD_ABORT:
				LedStatus_PostEvent(LED_EVT_ID_ABSENT);
				s_state = SESSION_ST_SAFE;
				UsbCmd_Log("session: abort -> SAFE");
				break;
			default:
				break;
			}
		}
	}
}
