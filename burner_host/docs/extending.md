# 扩展指南

固件会持续变化：新的扩展板、新的芯片、新的操作。下面按"改动落在哪里"说明。

## 新增一种芯片

**只改固件。** 在板级代码的 `chip_probe` 里识别它并填写 `bp_chip_info`（容量、擦除块、地址宽度、对齐、ID、型号名），在读、擦、编程回调里加上它的时序。上位机不维护芯片型号表，界面上的名称、容量、擦除块大小都来自 `CHIP_INFO`。

芯片有 OTP、CFI 表之类的额外区域时，在 `regions` 里列出来，烧录页的"读取区域"下拉框会自动出现对应选项。

## 新增一种扩展板

1. 固件：给它分配一个板型 ID，写进扩展板 EEPROM 的描述符（格式见 [protocol.md](protocol.md) 4.2）。槽位数量通过 `HELLO` 上报。
2. 上位机（可选，只为了显示名称和引脚表）：在 `unified_host/boards/` 新建一个模块：

```python
# unified_host/boards/my_board.py
from .common import BoardProfile

PROFILE = BoardProfile(
    board_id=0x0004,
    name="我的扩展板",
    summary="一句话说明",
    # pin_map=[("CE1", "PG6", "ce"), ...],  # 不写则沿用主机总线的默认引脚表
    # notes=["这块板需要注意的事项"],
)
```

然后在 `unified_host/boards/__init__.py` 末尾把它加进 import 和 `_PROFILES`。

没有登记的板型 ID 也能用：上位机显示"未登记的扩展板 XXXX"，烧录和诊断功能不受影响。

## 给某块扩展板加专用页面

写一个 `Page` 子类，再挂到该板型的 `extra_pages` 上。连接到这种板时导航栏会多出这一页，换成别的板时自动消失。

```python
# unified_host/ui/page_my_board.py
from .page import Page
from .widgets import button, card, label


class MyBoardPage(Page):
    title = "我的功能"
    subtitle = "这一页是做什么的。"

    def build(self) -> None:
        box, lay = card("操作")
        self.result = label("", "muted")
        self.btn = button("读取前 16 字节", self._run, "primary")
        lay.addWidget(self.btn)
        lay.addWidget(self.result)
        self.body.addWidget(box)
        self.body.addStretch(1)

    def on_connection_changed(self) -> None:
        self.btn.setEnabled(self.ctx.connected and not self.ctx.busy)

    def on_busy_changed(self, busy: bool) -> None:
        self.on_connection_changed()

    def _run(self) -> None:
        client = self.client
        # 所有设备通信都放进后台任务，界面不会卡住；同一时间只会有一个任务在跑
        self.ctx.run_task("读取", lambda task: client.read(1, 0, 16),
                          on_done=lambda data: self.result.setText(data.hex(" ").upper()))
```

```python
# unified_host/boards/my_board.py
def _page(ctx):
    from ..ui.page_my_board import MyBoardPage
    return MyBoardPage(ctx)

PROFILE = BoardProfile(board_id=0x0004, name="我的扩展板", extra_pages=[("我的功能", _page)])
```

`Page` 基类提供：`self.ctx`（连接状态、`run_task`、`log`、设置）、`self.client`（协议客户端）、`pick_open` / `pick_save` / `pick_dir`（记住上次目录的文件对话框），以及 `on_enter` / `on_leave` 钩子。`widgets.py` 里有统一样式的卡片、按钮、提示条、进度面板和确认框。

要加一个所有板型都能用的页面，把它加进 `unified_host/ui/main_window.py` 里构造页面的那个列表即可。

## 新增一条协议命令

1. 在 `docs/protocol.md` 里写清楚命令号、请求和应答的载荷、可能的状态码。
2. 固件：`firmware_ref/bp_proto.h` 加命令号，`bp_device.c` 写处理函数并加进 `handlers` 表；需要新的硬件能力就在 `bp_port` 里加一个回调。
3. 上位机：`unified_host/protocol.py` 的 `Cmd` 加命令号，`unified_host/client.py` 加一个方法。
4. 模拟器：`unified_host/sim/device.py` 加处理函数。界面开发和自动测试都靠它，不需要硬件。
5. 测试：在 `tests/` 里加用例；`tests/test_firmware_ref.py` 会让上位机直接和 C 实现对话。

旧固件不认识新命令时回 `UNSUPPORTED`。如果是一组可选功能，在 `HELLO` 的能力位里加一位，界面用 `client.supports(...)` 决定是否显示。

## 改动流程（多步操作）

读取、写入、擦除、校验的编排在 `unified_host/flows.py`，不依赖界面，可以直接在脚本或测试里调用：

```python
from unified_host import flows
from unified_host.client import BurnerClient
from unified_host.transport import SerialTransport

client = BurnerClient(SerialTransport("COM7"))
client.connect()
chip = client.chip_info(1)
flows.read_to_file(client, chip, "backup.bin")
client.close()
```

## 不用硬件做开发

```bash
python -m unified_host --sim iqr      # IQ-R/Q 扩展板，3 片并口 NOR
python -m unified_host --sim spi      # W25Q256，4 字节寻址
python -m unified_host --sim spi3     # W25Q256，但固件只用 3 字节寻址（演示上位机如何拒绝）
python -m unified_host --sim blank    # EEPROM 还没写板 ID 的新板
python -m unified_host --sim legacy   # 只有文本命令的旧固件（兼容模式）
python -m pytest                      # 全部自动测试
python tools/screenshots.py shots     # 无显示环境下把主要页面截图，检查外观
```
