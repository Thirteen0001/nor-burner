#ifndef UI_WAIT_INSERT_H
#define UI_WAIT_INSERT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void UiWaitInsert_Init(void);
void UiWaitInsert_Task(void *arg);

#ifdef __cplusplus
}
#endif

#endif
