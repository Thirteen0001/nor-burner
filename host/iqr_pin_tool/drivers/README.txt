IQ-R / Q programmer USB CDC virtual COM port
============================================

The new firmware enumerates a USB CDC ACM virtual COM port on the
STM32F407 USB OTG FS connector (PA11 = DM, PA12 = DP):

  VID: 0x0483  (STMicroelectronics)
  PID: 0x5740  (STM32 Virtual ComPort)
  Product string: STM32 Virtual ComPort

Windows 10 and Windows 11 bind the in-box usbser.sys driver automatically.
No custom INF is required, and none is shipped here.

This is intentionally NOT the original R demo USB identity. The linked
R burner firmware (R / R-programmer / demo) is a WinUSB vendor bulk device
(VID 0x1209, PID 0xF407, product STM32 NOR Flash Reader), not a virtual
COM port. Reusing that VID/PID with a CDC class would confuse Windows
driver matching. The existing pin-control host talks a text line protocol
(HOLD / PIN / SAFE / STAT / ID) over a COM port, so CDC is the correct
class for this firmware.

If an older Windows version does not create a COM port:

  1. Confirm you plugged the STM32 core-board USB OTG connector, not
     only the FTDI USART adapter (VID 0x0403 PID 0x6001) and not COM1.
  2. In Device Manager, look for STM32 Virtual ComPort or a CDC
     device under Ports (COM and LPT) or Other devices.
  3. For Windows 7, install the STMicroelectronics Virtual COM Port
     driver from ST (STSW-STM32102). Do not invent a custom INF.

The pin tool auto-enumerates this 0483:5740 port first.
