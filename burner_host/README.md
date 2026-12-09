# 烧录器上位机

STM32 烧录器的统一上位机。原来的两个程序（旧 C# 烧录上位机、新的 `iqr_pin_tool` 引脚诊断工具）合并成一个入口：识别、完整读取、写入、擦除、校验、二进制编辑、文件对比、扩展板 EEPROM、引脚诊断都在同一个窗口里。

![烧录页](docs/images/burn.png)

## 先看这里：现在能用什么

| 功能 | 现网固件（只有文本命令） | 实现了 BP1 协议的固件 | 内置模拟设备 |
| --- | --- | --- | --- |
| 引脚诊断：HOLD、单脚置位、SAFE、STAT | 可用 | 可用 | 可用 |
| 槽位只读识别 ID | 可用 | 可用 | 可用 |
| 识别扩展板、读写 EEPROM | 不可用 | 可用 | 可用 |
| 芯片完整读取、写入、擦除、校验、查空 | 不可用 | 可用 | 可用 |
| 二进制编辑、文件对比 | 可用（不需要设备） | 可用 | 可用 |

- 现网固件没有任何读、写、擦 Flash 的命令，所以这些功能需要固件按 [docs/protocol.md](docs/protocol.md) 实现 BP1 协议。`firmware_ref/` 是可移植的 C 参考实现和接入说明。
- **没有在真实硬件上测试过。** 开发环境里没有烧录器，也没有固件工程。上位机是对着内置模拟器和 PC 上编译的 C 参考实现验证的；连接现网固件的兼容模式是按文本命令的格式用模拟器验证的。第一次接真机请先用引脚诊断页和只读识别确认通信正常。
- Windows 的 exe 需要在 Windows 上运行 `build_exe.bat` 生成，仓库里不带。在 Linux 上试过同样的 PyInstaller 打包并能启动。

## 运行

需要 Python 3.10 或更新版本。

```bash
pip install -r requirements.txt
python -m unified_host
```

没有硬件时可以直接连模拟设备，所有流程都能走一遍：

```bash
python -m unified_host --sim iqr
```

也可以在界面的设备下拉框里选"模拟：…"再点连接。可选的场景：`iqr`（IQ-R/Q 板，3 片并口 NOR）、`tsop`、`spi`（W25Q256，4 字节寻址）、`spi3`（固件只用 3 字节寻址，演示拒绝）、`blank`（EEPROM 未写板 ID）、`legacy`（只有文本命令的旧固件）。

依赖：

| 包 | 用途 |
| --- | --- |
| PySide6 | 界面（Qt） |
| pyserial | USB 虚拟串口 |
| pytest、pyinstaller | 仅开发和打包需要，见 `requirements-dev.txt` |

Linux 上运行界面还需要 `libegl1 libgl1 libxkbcommon0 libfontconfig1 libdbus-1-3 libxcb-cursor0`。

## 打包成单个 exe（Windows）

```bat
build_exe.bat
```

生成 `dist\BurnerHost.exe`，拷到没有 Python 的电脑上可以直接运行。

## 连接 STM32

1. 用 USB 线连接 **STM32 核心板自己的 USB 口**（不是调试口）。Windows 10/11 会自动装好驱动，设备管理器里显示为"USB 串行设备"或"STMicroelectronics Virtual COM Port"。
2. 打开上位机。设备下拉框只列出 VID 0483 / PID 5740 的端口，正常情况下只有一个，点"连接"。
3. 连接后顶部显示固件版本和识别到的扩展板。

端口选择的规则：

- 主板的 COM1 和 FTDI 调试口（VID 0403）永远不会出现在列表里，手动指定也会被拒绝。
- 勾选"显示其他串口"可以列出其他 USB 串口（驱动没有正确上报 VID/PID 时用）。
- 找不到端口：换一根能传数据的 USB 线；确认插的是核心板的 USB 口；在设备管理器里看有没有带感叹号的设备。

连接时上位机先发一帧 `HELLO`。固件应答则进入完整模式；没有应答就改用文本命令 `STAT` 确认设备，进入兼容模式（只开放引脚诊断和只读识别，读写擦按钮禁用并说明原因）。

## 使用上的几条规则

- **进度**：读取、写入、擦除、校验都显示数字百分比（如 12.3%）、进度条、已完成 / 总量、速度、剩余时间和当前地址。多步操作（如 擦除 → 写入 → 校验）另有总进度。
- **读取是完整读取**：按块读，每块带 CRC 并核对地址和长度，最后核对总长度；先写临时文件，全部成功才改名，取消或出错不会留下半截文件。
- **不勾"写入前擦除"也能写**：上位机先读回目标区域，确认文件只需要把位从 1 写成 0。不满足就在动芯片之前拒绝，并指出第一个不能写的地址。
- **写入前自动备份**是可选项，默认不勾。
- **文件大小**：文件比芯片大，拒绝；比芯片小，只写文件覆盖的范围并在确认框里说明；长度不满足芯片的写入对齐，拒绝。
- **W25Q256**（JEDEC `EF 40 19`，32MB）必须用 4 字节地址。固件上报的地址宽度覆盖不到的范围，上位机拒绝读写擦。
- **板 ID**：`0001` TSOP48/56，`0002` FX5U，`0003` IQ-R/Q。上位机不会自动写 EEPROM，也不发 `EEID` / `EEID_IQR`。只有在"扩展板"页输入确认词后才会写，并先备份原内容。
- **安全态**：离开引脚诊断页、断开连接、关闭窗口、操作被取消时，都回到安全态（全部 CE 高，RESET# / OE# / WE# 高）。WP# 硬件接 VIO，不可控；PG8 是 CE3。
- 整片擦除需要输入"擦除"两个字确认。

## 目录结构

```
burner_host.py            启动入口（PyInstaller 用）
build_exe.bat             Windows 打包脚本
requirements.txt          运行依赖
requirements-dev.txt      测试与打包依赖
unified_host/
  main.py                 程序入口：python -m unified_host
  protocol.py             BP1 帧格式、命令号、状态码、结构体编解码
  transport.py            串口发现与筛选（躲开 COM1 / FTDI）、收发
  client.py               协议客户端：请求/应答、重试、进度事件、中止、文本兼容模式
  flows.py                操作编排：完整读取、写入、擦除、校验、位兼容检查、备份
  progress.py             百分比、速度、剩余时间
  eeprom.py               扩展板描述符的生成与解析
  integrity.py            读出文件的地址回绕检查
  compare.py              文件对比
  settings.py             用户设置
  boards/                 板型注册表：每种扩展板一个文件
  sim/                    设备模拟器
  ui/
    main_window.py        主窗口：导航、连接栏、日志
    context.py            连接状态与后台任务
    page.py               页面基类
    page_burn.py          烧录：识别、读取、写入、擦除、校验、查空
    page_board.py         扩展板：板型识别、EEPROM
    page_pins.py          引脚诊断
    page_hex.py           二进制编辑
    page_compare.py       文件对比
    theme.py, widgets.py  浅色 / 深色主题与通用控件
firmware_ref/             BP1 设备端的 C 参考实现与接入说明
docs/
  protocol.md             协议规范
  extending.md            如何新增扩展板、芯片、页面、命令
tests/                    自动测试
tools/screenshots.py      无显示环境下生成界面截图
```

## 旧功能和新功能是怎么合并的

| 来源 | 功能 | 现在的位置 |
| --- | --- | --- |
| 旧 C# 上位机 | 识别、读取、写入、擦除、校验 | 烧录页 |
| 旧 C# 上位机 | 二进制编辑（跳转、搜索、书签、数据解析） | 二进制编辑页；可以把文件直接送去烧录页 |
| 旧 C# 上位机 | 文件对比（按块结论、差异区间、导出 CSV） | 文件对比页 |
| `iqr_pin_tool` | HOLD、单脚置位、SAFE、STAT、槽位只读 ID | 引脚诊断页 |
| 新增 | 扩展板识别、EEPROM 查看与受保护的写入 | 扩展板页 |

通信协议：旧 C# 上位机走 WinUSB（1209:F407），与现在枚举为 CDC（0483:5740）的固件不通；`iqr_pin_tool` 走 CDC 上的文本命令，但文本命令里没有读写擦。统一上位机只用 CDC 一种传输，在上面定义了二进制帧协议 BP1，同时保留对文本命令的兼容。细节和取舍见 [docs/protocol.md](docs/protocol.md)。

旧 C# 工程的源码没有并入本仓库：界面是用 Python 重写的，功能划分和操作习惯沿用旧上位机。

## 测试

```bash
pip install -r requirements-dev.txt
python -m pytest
```

无显示环境加 `QT_QPA_PLATFORM=offscreen`。测试内容：协议编解码、丢帧和坏 CRC 的重试、完整读取、带擦除和不带擦除的写入、大小与对齐检查、校验、擦除、中止后回安全态、W25Q256 寻址规则、EEPROM 不被隐式写入、兼容模式、界面主要操作，以及上位机与 C 参考实现的对拍（需要 gcc，没有则跳过）。

## 扩展

新增扩展板、芯片、页面或协议命令的做法见 [docs/extending.md](docs/extending.md)。
