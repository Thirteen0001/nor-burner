#ifndef USB_CMD_H
#define USB_CMD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Line protocol on USB CDC VCP and USART1 (115200 8N1). */
void UsbCmd_Init(void);
void UsbCmd_Log(const char *msg);
void UsbCmd_Task(void *arg);
void UsbCmd_OnTextByte(uint8_t ch);

#ifdef __cplusplus
}
#endif

#endif /* USB_CMD_H */
