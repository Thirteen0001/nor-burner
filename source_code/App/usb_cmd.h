#ifndef USB_CMD_H
#define USB_CMD_H

#ifdef __cplusplus
extern "C" {
#endif

/* Boundary for future USB CDC; currently USART1 status log. */
void UsbCmd_Init(void);
void UsbCmd_Log(const char *msg);
void UsbCmd_Task(void *arg);

#ifdef __cplusplus
}
#endif

#endif /* USB_CMD_H */
