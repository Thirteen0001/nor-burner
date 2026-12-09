"""界面主题：浅色与深色两套配色，同一份样式表。"""
from __future__ import annotations

UI_FONTS = '"Microsoft YaHei UI", "PingFang SC", "Noto Sans CJK SC", "WenQuanYi Micro Hei", "Segoe UI"'
MONO_FONTS = '"Cascadia Mono", "Consolas", "JetBrains Mono", "DejaVu Sans Mono", "WenQuanYi Micro Hei Mono"'

PALETTES = {
    "light": dict(
        bg="#F3F5F9", surface="#FFFFFF", surface2="#F7F9FC", border="#E2E7EF", text="#1B2332",
        muted="#6C778A", primary="#2F6FED", primary_hover="#2459C9", primary_soft="#E8F0FF",
        danger="#D64545", danger_hover="#B83737", danger_soft="#FDECEC", ok="#1A9A5E", ok_soft="#E5F6EE",
        warn="#B9730B", warn_soft="#FFF4DF", sidebar="#131C2E", sidebar_text="#A9B4C8",
        sidebar_hover="#1E2A42", input="#FFFFFF", disabled="#B4BCCB", disabled_bg="#EEF1F6",
        track="#E6EAF1", modified="#FFE7B3", match="#BFE3FF", diff="#F6C1C1",
    ),
    "dark": dict(
        bg="#12161E", surface="#1B212D", surface2="#212836", border="#2C3546", text="#E5E9F1",
        muted="#8C97AB", primary="#4C8DFF", primary_hover="#6CA2FF", primary_soft="#1F2F52",
        danger="#E5645F", danger_hover="#F07F7A", danger_soft="#3A2224", ok="#3CCB86", ok_soft="#19342A",
        warn="#E3A548", warn_soft="#3A2E19", sidebar="#0C1017", sidebar_text="#8C97AB",
        sidebar_hover="#182033", input="#151A24", disabled="#566074", disabled_bg="#232A38",
        track="#2A3242", modified="#6B5420", match="#1F4A75", diff="#8A3330",
    ),
}

_QSS = """
* {{ font-family: {ui}; font-size: 13px; color: {text}; outline: none; }}
QMainWindow, QDialog, QWidget#root {{ background: {bg}; }}
QToolTip {{ background: {surface}; color: {text}; border: 1px solid {border}; padding: 4px 6px; }}

QWidget#sidebar {{ background: {sidebar}; }}
QWidget#sidebar QLabel {{ color: {sidebar_text}; }}
QLabel#brand {{ color: #FFFFFF; font-size: 17px; font-weight: 700; }}
QLabel#brandSub {{ color: {sidebar_text}; font-size: 11px; }}
QPushButton#nav {{
    background: transparent; color: {sidebar_text}; border: none; border-radius: 8px;
    padding: 10px 14px; text-align: left; font-size: 14px;
}}
QPushButton#nav:hover {{ background: {sidebar_hover}; color: #FFFFFF; }}
QPushButton#nav:checked {{ background: {primary}; color: #FFFFFF; font-weight: 600; }}
QPushButton#ghost {{
    background: transparent; color: {sidebar_text}; border: 1px solid {sidebar_hover};
    border-radius: 8px; padding: 7px 10px;
}}
QPushButton#ghost:hover {{ color: #FFFFFF; border-color: {sidebar_text}; }}

QFrame#card {{ background: {surface}; border: 1px solid {border}; border-radius: 12px; }}
QFrame#tile {{ background: {surface2}; border: 1px solid {border}; border-radius: 10px; }}
QFrame#chip {{ background: {surface}; border: 1px solid {border}; border-radius: 12px; }}
QFrame#chip[selected="true"] {{ border: 2px solid {primary}; background: {primary_soft}; }}
QFrame#chip[empty="true"] {{ background: {surface2}; }}
QFrame#line {{ background: {border}; max-height: 1px; min-height: 1px; border: none; }}

QLabel {{ background: transparent; }}
QLabel[role="h1"] {{ font-size: 20px; font-weight: 700; }}
QLabel[role="title"] {{ font-size: 14px; font-weight: 600; }}
QLabel[role="muted"] {{ color: {muted}; }}
QLabel[role="caption"] {{ color: {muted}; font-size: 11px; }}
QLabel[role="value"] {{ font-size: 15px; font-weight: 600; }}
QLabel[role="mono"] {{ font-family: {mono}; }}
QLabel[role="percent"] {{ font-size: 38px; font-weight: 700; color: {primary}; }}
QLabel[role="chipname"] {{ font-size: 16px; font-weight: 700; }}
QLabel[state="ok"] {{ background: {ok_soft}; color: {ok}; border-radius: 8px; padding: 8px 12px; }}
QLabel[state="error"] {{ background: {danger_soft}; color: {danger}; border-radius: 8px; padding: 8px 12px; }}
QLabel[state="warn"] {{ background: {warn_soft}; color: {warn}; border-radius: 8px; padding: 8px 12px; }}
QLabel[state="info"] {{ background: {primary_soft}; color: {primary}; border-radius: 8px; padding: 8px 12px; }}
QLabel[pill="on"] {{ background: {ok_soft}; color: {ok}; border-radius: 10px; padding: 3px 10px; font-weight: 600; }}
QLabel[pill="off"] {{ background: {disabled_bg}; color: {muted}; border-radius: 10px; padding: 3px 10px; font-weight: 600; }}
QLabel[pill="warn"] {{ background: {warn_soft}; color: {warn}; border-radius: 10px; padding: 3px 10px; font-weight: 600; }}
QLabel[level="1"] {{ background: {ok_soft}; color: {ok}; border-radius: 6px; padding: 2px 8px; font-weight: 600; }}
QLabel[level="0"] {{ background: {warn_soft}; color: {warn}; border-radius: 6px; padding: 2px 8px; font-weight: 600; }}
QLabel[level="?"] {{ background: {disabled_bg}; color: {muted}; border-radius: 6px; padding: 2px 8px; }}

QPushButton {{
    background: {surface}; border: 1px solid {border}; border-radius: 8px; padding: 7px 14px; min-height: 18px;
}}
QPushButton:hover {{ border-color: {primary}; color: {primary}; }}
QPushButton:pressed {{ background: {primary_soft}; }}
QPushButton:disabled {{ color: {disabled}; background: {disabled_bg}; border-color: {border}; }}
QPushButton[kind="primary"] {{ background: {primary}; border-color: {primary}; color: #FFFFFF; font-weight: 600; }}
QPushButton[kind="primary"]:hover {{ background: {primary_hover}; border-color: {primary_hover}; color: #FFFFFF; }}
QPushButton[kind="danger"] {{ background: {surface}; border-color: {danger}; color: {danger}; font-weight: 600; }}
QPushButton[kind="danger"]:hover {{ background: {danger}; color: #FFFFFF; }}
QPushButton[kind="primary"]:disabled, QPushButton[kind="danger"]:disabled {{
    color: {disabled}; background: {disabled_bg}; border-color: {border};
}}
QPushButton[kind="small"] {{ padding: 3px 10px; border-radius: 6px; }}
QPushButton[kind="seg"] {{ padding: 6px 14px; }}
QPushButton[kind="seg"]:checked {{ background: {primary}; border-color: {primary}; color: #FFFFFF; font-weight: 600; }}

QLineEdit, QComboBox, QSpinBox, QPlainTextEdit, QTextEdit {{
    background: {input}; border: 1px solid {border}; border-radius: 8px; padding: 6px 9px;
    selection-background-color: {primary}; selection-color: #FFFFFF;
}}
QLineEdit:focus, QComboBox:focus, QSpinBox:focus {{ border-color: {primary}; }}
QLineEdit:read-only {{ background: {surface2}; color: {muted}; }}
QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled {{ color: {disabled}; background: {disabled_bg}; }}
QComboBox::drop-down {{ border: none; width: 22px; }}
QComboBox QAbstractItemView {{
    background: {surface}; border: 1px solid {border}; selection-background-color: {primary_soft};
    selection-color: {text}; outline: none;
}}
QPlainTextEdit#log {{ font-family: {mono}; font-size: 12px; border-radius: 10px; }}
QPlainTextEdit#dump {{ font-family: {mono}; font-size: 12px; }}

QCheckBox {{ spacing: 7px; }}
QCheckBox:disabled {{ color: {disabled}; }}

QProgressBar {{ background: {track}; border: none; border-radius: 6px; min-height: 12px; max-height: 12px; }}
QProgressBar::chunk {{ background: {primary}; border-radius: 6px; }}

QTableView, QTableWidget {{
    background: {surface}; alternate-background-color: {surface2}; border: 1px solid {border};
    border-radius: 10px; gridline-color: {border}; selection-background-color: {primary_soft};
    selection-color: {text};
}}
QTableView#hex {{ font-family: {mono}; font-size: 13px; gridline-color: transparent; }}
QHeaderView {{ background: transparent; }}
QHeaderView::section {{
    background: {surface2}; color: {muted}; border: none; border-bottom: 1px solid {border};
    padding: 5px 8px; font-weight: 600;
}}
QTableView#hex QHeaderView::section {{ font-family: {mono}; padding: 4px 6px; }}
QTableCornerButton::section {{ background: {surface2}; border: none; }}

QScrollArea {{ background: transparent; border: none; }}
QScrollArea > QWidget > QWidget {{ background: transparent; }}
QScrollBar:vertical {{ background: transparent; width: 10px; margin: 2px; }}
QScrollBar::handle:vertical {{ background: {disabled}; border-radius: 4px; min-height: 30px; }}
QScrollBar:horizontal {{ background: transparent; height: 10px; margin: 2px; }}
QScrollBar::handle:horizontal {{ background: {disabled}; border-radius: 4px; min-width: 30px; }}
QScrollBar::add-line, QScrollBar::sub-line {{ width: 0; height: 0; }}
QScrollBar::add-page, QScrollBar::sub-page {{ background: transparent; }}
QSplitter::handle {{ background: transparent; }}
QMessageBox, QInputDialog {{ background: {surface}; }}
"""


def stylesheet(theme: str) -> str:
    palette = PALETTES.get(theme, PALETTES["light"])
    return _QSS.format(ui=UI_FONTS, mono=MONO_FONTS, **palette)


def color(theme: str, name: str) -> str:
    return PALETTES.get(theme, PALETTES["light"])[name]


def apply(app, theme: str) -> None:
    """样式表之外再设一份调色板，让复选框等原生绘制的控件也跟随主题。"""
    from PySide6.QtGui import QColor, QPalette

    p = PALETTES.get(theme, PALETTES["light"])
    pal = QPalette()
    for role, key in (
        (QPalette.ColorRole.Window, "bg"), (QPalette.ColorRole.Base, "input"),
        (QPalette.ColorRole.AlternateBase, "surface2"), (QPalette.ColorRole.Text, "text"),
        (QPalette.ColorRole.WindowText, "text"), (QPalette.ColorRole.Button, "surface"),
        (QPalette.ColorRole.ButtonText, "text"), (QPalette.ColorRole.Highlight, "primary"),
        (QPalette.ColorRole.ToolTipBase, "surface"), (QPalette.ColorRole.ToolTipText, "text"),
        (QPalette.ColorRole.PlaceholderText, "muted"),
    ):
        pal.setColor(role, QColor(p[key]))
    pal.setColor(QPalette.ColorRole.HighlightedText, QColor("#FFFFFF"))
    pal.setColor(QPalette.ColorGroup.Disabled, QPalette.ColorRole.Text, QColor(p["disabled"]))
    pal.setColor(QPalette.ColorGroup.Disabled, QPalette.ColorRole.WindowText, QColor(p["disabled"]))
    app.setPalette(pal)
    app.setStyleSheet(stylesheet(theme))
