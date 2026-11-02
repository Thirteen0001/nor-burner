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
	SESSION_ST_BUSY
} session_state_t;

typedef enum {
	SESSION_CMD_PROBE = 0,
	SESSION_CMD_PROGRAM_DEMO,
	SESSION_CMD_ABORT
} session_cmd_t;

void Session_Init(void);
BaseType_t Session_PostCmd(session_cmd_t cmd);
session_state_t Session_GetState(void);
void Session_Task(void *arg);

#ifdef __cplusplus
}
#endif

#endif /* SESSION_H */
