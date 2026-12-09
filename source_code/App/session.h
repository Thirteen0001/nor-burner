#ifndef SESSION_H
#define SESSION_H

#include <stdint.h>
#include "FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	SESSION_ST_SAFE = 0,
	SESSION_ST_PROBE,
	SESSION_ST_ARMED,
	SESSION_ST_BUSY,
	SESSION_ST_MANUAL
} session_state_t;

typedef enum {
	SESSION_CMD_PROBE = 0,
	SESSION_CMD_PROGRAM_DEMO,
	SESSION_CMD_ABORT,
	SESSION_CMD_PIN_SAFE,
	SESSION_CMD_PIN_SET,
	SESSION_CMD_PIN_HOLD,
	SESSION_CMD_PIN_ID,
	SESSION_CMD_PIN_KEEP,
	SESSION_CMD_PIN_STAT
} session_cmd_t;

typedef struct {
	session_cmd_t cmd;
	uint8_t slot;
	uint8_t net_id;
	uint8_t level;
} session_msg_t;

void Session_Init(void);
BaseType_t Session_PostCmd(session_cmd_t cmd);
BaseType_t Session_PostMsg(const session_msg_t *msg);
session_state_t Session_GetState(void);
void Session_Task(void *arg);

#ifdef __cplusplus
}
#endif

#endif /* SESSION_H */

