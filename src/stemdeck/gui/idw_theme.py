# -*- coding: utf-8 -*-
# 本文件是 design-system/tokens/theme.py 的逐值副本（vendored），不在本仓修改色值。
# 来源：D:/Ai-Files/Repos/design-system/tokens/theme.py
# 源文件 SHA256：0b87874e574b1f620510055952eb65eb841485925d4002e7314829102cfa9920
# 同步方式：源文件变更后重新复制本文件并更新上面两行；可用 tools/check-theme-sync.ps1 核对。
# 下面 EXTRA_QSS 是本仓追加的组件规则，只引用本文件已有常量，不新增色值。
"""7F-IDW 设计系统 · PySide6 / Qt 适配层
派生自 tokens/design-tokens.json，请勿在此文件中发明新值。

用法（与 audio-dedup 现有 API 兼容，迁移时 import 换成这个即可）::

    from theme import T, QSS
    app.setStyleSheet(QSS)
    label.setStyleSheet(f"color: {T.text_primary};")

约定：
- 所有色值只在此文件出现一次，界面代码一律引用 T.xxx。
- 数字、时间码、路径一律用 T.MONO_FONT。
- 圆角最大 6px，边框永远 1px。
"""

# ============ Layer 2 · Semantic · Surface ============
SURFACE_0 = "#0d1015"
SURFACE_1 = "#14181f"
SURFACE_2 = "#1a1f28"
SURFACE_3 = "#20262f"
SURFACE_HOVER = "#242b35"   # 控件 hover 底
SURFACE_ACTIVE = "#2b323d"  # 控件按下底
SURFACE_ROW = "#171c24"
BRAND_PLATE = "#0d1015"     # 品牌底板：Logo 底垫恒为深色，明暗两套下都不反转

# ============ Overlay（半透明叠加，QSS 里可直接用于背景） ============
OVERLAY_WEAK = "#ffffff08"    # 轻量叠加：行 hover、分区底
OVERLAY_BASE = "#ffffff10"
OVERLAY_STRONG = "#ffffff1a"

# ============ Border ============
BORDER_SUBTLE = "#242a34"
BORDER_STRONG = "#333b47"
BORDER_HOVER = "#414b59"
BORDER_FOCUS = "#a87c2c"

# ============ Text ============
TEXT_PRIMARY = "#dfe6f0"
TEXT_SECONDARY = "#97a3b6"
TEXT_TERTIARY = "#6b7788"
TEXT_DISABLED = "#4d5764"
TEXT_ON_ACCENT = "#0d1015"

# ============ Accent · Action（能点的东西） ============
ACTION_BASE = "#6aa9e0"
ACTION_HOVER = "#8fc2ec"
ACTION_PRESSED = "#4d92cf"
ACTION_WASH = "#15283a"
ACTION_LINE = "#2f6ea8"
ACTION_HOVER_WASH = "#1b3448"

# ============ Accent · Signal（数据本身） ============
# 旧名兼容：ACCENT / ACCENT_DIM / ACCENT_SOFT
ACCENT = "#d9a441"
ACCENT_BRIGHT = "#e3b45a"
ACCENT_DIM = "#a87c2c"
ACCENT_SOFT = "#3a2f1c"

# ============ Status ============
DANGER = "#d4635c"
DANGER_LINE = "#a84943"
DANGER_WASH = "#2a1a1a"
WARNING = "#e8c076"
OK = "#8dcbb7"

# ============ Overlay ============
SCRIM = "#080a0cbb"
SHADOW_LG = "0 24px 80px #00000088"
SHADOW_SM = "0 4px 16px #00000055"

# ============ Typography ============
UI_FONT = '"Microsoft YaHei UI", "Segoe UI", sans-serif'
MONO_FONT = '"Consolas", "Cascadia Mono", monospace'

FS_MICRO = "11px"
FS_SMALL = "12px"
FS_BODY = "13px"
FS_TITLE = "15px"
FS_STAT = "20px"
FS_DISPLAY = "28px"

# ============ Space（4 的倍数） ============
SP_1, SP_2, SP_3, SP_4, SP_6, SP_8 = "4px", "8px", "12px", "16px", "24px", "32px"

# ============ Radius（封顶 6px） ============
R_XS, R_SM, R_MD, R_PILL = "3px", "4px", "6px", "999px"

# ============ Density ============
# 换档时只改这三个值，全表跟着变
ROW_H = 22
CTL_H = 24
PAD_Y = 3
PAD_X = 6


class _Tokens:
    """语义名点取入口：T.text_primary / T.action_base / T.signal_base。"""

    surface_0 = SURFACE_0
    surface_1 = SURFACE_1
    surface_2 = SURFACE_2
    surface_3 = SURFACE_3
    surface_row = SURFACE_ROW

    border_subtle = BORDER_SUBTLE
    border_strong = BORDER_STRONG
    border_hover = BORDER_HOVER
    border_focus = BORDER_FOCUS

    text_primary = TEXT_PRIMARY
    text_secondary = TEXT_SECONDARY
    text_tertiary = TEXT_TERTIARY
    text_disabled = TEXT_DISABLED
    text_on_accent = TEXT_ON_ACCENT

    action_base = ACTION_BASE
    action_hover = ACTION_HOVER
    action_pressed = ACTION_PRESSED
    action_wash = ACTION_WASH
    action_line = ACTION_LINE

    # Signal（旧 API 的 ACCENT 一族指向这里）
    signal_base = ACCENT
    signal_bright = ACCENT_BRIGHT
    signal_dim = ACCENT_DIM
    signal_wash = ACCENT_SOFT
    accent = ACCENT

    danger = DANGER
    danger_line = DANGER_LINE
    danger_wash = DANGER_WASH
    warning = WARNING
    success = OK

    UI_FONT = UI_FONT
    MONO_FONT = MONO_FONT


T = _Tokens()


QSS = f"""
/* ============================================================
   7F-IDW 单一样式真源 · 派生自 design-tokens.json
   只准改 tokens 文件，不要在这里手改具体色值
   ============================================================ */

QWidget {{
    background: {SURFACE_0};
    color: {TEXT_PRIMARY};
    font-family: {UI_FONT};
    font-size: {FS_BODY};
}}
QLabel {{ background: transparent; }}
QMainWindow, QDialog {{ background: {SURFACE_0}; }}

/* ---------- Card / Panel ---------- */
QFrame#Card {{
    background: {SURFACE_1};
    border: 1px solid {BORDER_SUBTLE};
    border-radius: {R_MD};
}}
QFrame#Topbar {{ background: {SURFACE_1}; border-bottom: 1px solid {BORDER_SUBTLE}; }}
QGroupBox {{
    background: {SURFACE_1};
    border: 1px solid {BORDER_SUBTLE};
    border-radius: {R_MD};
    margin-top: 10px;
    padding-top: 8px;
}}
QGroupBox::title {{ subcontrol-origin: margin; left: 10px; color: {TEXT_TERTIARY}; font-size: {FS_MICRO}; }}

/* ---------- Typography ---------- */
QLabel#Title {{ font-size: {FS_TITLE}; font-weight: 600; color: {TEXT_PRIMARY}; letter-spacing: 0.3px; }}
QLabel#Subtitle {{ color: {TEXT_TERTIARY}; font-size: {FS_MICRO}; }}
QLabel#StatValue {{ font-family: {MONO_FONT}; font-size: {FS_STAT}; font-weight: 600; color: {TEXT_PRIMARY}; }}
QLabel#StatLabel {{ color: {TEXT_TERTIARY}; font-size: {FS_MICRO}; }}
QLabel#SectionTitle {{ color: {TEXT_TERTIARY}; font-size: {FS_MICRO}; font-weight: 600; letter-spacing: 1.2px; }}
QLabel#Mono {{ font-family: {MONO_FONT}; }}

/* ---------- Badge ---------- */
QLabel#Badge {{
    background: {SURFACE_2}; color: {TEXT_SECONDARY};
    border: 1px solid {BORDER_STRONG}; border-radius: {R_PILL};
    padding: 3px 10px; font-size: {FS_MICRO};
}}

/* ---------- Input ---------- */
QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox {{
    background: {SURFACE_2}; color: {TEXT_PRIMARY};
    border: 1px solid {BORDER_SUBTLE}; border-radius: {R_SM};
    padding: 7px 9px;
    selection-background-color: {ACTION_WASH};
}}
QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus {{
    border-color: {BORDER_FOCUS};
}}
QLineEdit:disabled, QComboBox:disabled {{ color: {TEXT_DISABLED}; background: {SURFACE_1}; }}
QComboBox::drop-down {{ border: none; width: 22px; }}
QComboBox QAbstractItemView {{
    background: {SURFACE_2}; color: {TEXT_PRIMARY};
    selection-background-color: {ACTION_WASH};
    border: 1px solid {BORDER_STRONG}; outline: 0;
}}

/* ---------- Button ---------- */
QPushButton {{
    background: {SURFACE_2}; color: {TEXT_SECONDARY};
    border: 1px solid {BORDER_STRONG}; border-radius: {R_SM};
    padding: 7px 14px; font-weight: 500;
}}
QPushButton:hover {{ background: {SURFACE_HOVER}; color: {TEXT_PRIMARY}; border-color: {BORDER_HOVER}; }}
QPushButton:pressed {{ background: {SURFACE_ACTIVE}; }}
QPushButton:disabled {{ color: {TEXT_DISABLED}; border-color: {BORDER_SUBTLE}; background: {SURFACE_1}; }}

/* 主按钮：洗底 + 描边 + 彩色字，不做实心彩色块 */
QPushButton#Primary {{ background: {ACTION_WASH}; border-color: {ACTION_LINE}; color: {ACTION_BASE}; }}
QPushButton#Primary:hover {{ background: {ACTION_HOVER_WASH}; color: {ACTION_HOVER}; border-color: {ACTION_BASE}; }}
QPushButton#Primary:disabled {{ background: {SURFACE_1}; border-color: {BORDER_SUBTLE}; color: {TEXT_DISABLED}; }}

QPushButton#Danger {{ background: transparent; border-color: {DANGER_LINE}; color: {DANGER}; }}
QPushButton#Danger:hover {{ background: {DANGER_WASH}; border-color: {DANGER}; }}
QPushButton#Danger:disabled {{ background: transparent; border-color: {BORDER_SUBTLE}; color: {TEXT_DISABLED}; }}

QPushButton#Ghost {{ background: transparent; border-color: transparent; color: {TEXT_TERTIARY}; padding: 4px 8px; }}
QPushButton#Ghost:hover {{ color: {TEXT_PRIMARY}; background: {SURFACE_2}; }}

/* 表格里的播放小按钮：无框，hover 才上色 */
QPushButton#PlayCell {{ background: transparent; color: {TEXT_TERTIARY}; border: none; padding: 0; }}
QPushButton#PlayCell:hover {{ color: {ACTION_BASE}; }}
QPushButton#PlayCell:disabled {{ color: {TEXT_DISABLED}; }}

/* ---------- Table / Tree ---------- */
QTableWidget, QTableView, QTreeWidget {{
    background: {SURFACE_1}; alternate-background-color: {SURFACE_ROW};
    color: {TEXT_PRIMARY}; gridline-color: {BORDER_SUBTLE};
    border: 1px solid {BORDER_SUBTLE}; border-radius: {R_SM};
    selection-background-color: {ACCENT_SOFT}; selection-color: {TEXT_PRIMARY};
    outline: 0;
}}
QTableWidget::item {{ padding: 3px 6px; border: none; }}
QTableWidget::item:selected {{ background: {ACCENT_SOFT}; color: {TEXT_PRIMARY}; }}
QTreeWidget::item {{ padding: 3px 2px; }}
QTreeWidget::item:selected {{ background: {ACCENT_SOFT}; color: {TEXT_PRIMARY}; }}
QTreeWidget::branch {{ background: transparent; }}
QHeaderView::section {{
    background: {SURFACE_0}; color: {TEXT_TERTIARY};
    border: none; border-right: 1px solid {BORDER_SUBTLE}; border-bottom: 1px solid {BORDER_SUBTLE};
    padding: 7px 6px; font-size: {FS_MICRO}; font-weight: 600; letter-spacing: 0.4px;
}}
QHeaderView::section:hover {{ color: {TEXT_SECONDARY}; }}

/* ---------- 日志/代码区：强制等宽 ---------- */
QPlainTextEdit, QTextEdit {{
    background: {SURFACE_1}; color: {TEXT_SECONDARY};
    border: 1px solid {BORDER_SUBTLE}; border-radius: {R_SM};
    font-family: {MONO_FONT}; font-size: {FS_MICRO};
}}

/* ---------- Tab ---------- */
QTabWidget::pane {{ border: 1px solid {BORDER_SUBTLE}; border-radius: {R_SM}; top: -1px; }}
QTabBar::tab {{
    background: transparent; color: {TEXT_TERTIARY};
    padding: 7px 16px; border: none; border-bottom: 2px solid transparent;
}}
QTabBar::tab:selected {{ color: {ACTION_BASE}; border-bottom: 2px solid {ACTION_LINE}; }}
QTabBar::tab:hover {{ color: {TEXT_SECONDARY}; }}

/* ---------- Slider ---------- */
QSlider::groove:horizontal {{ background: {SURFACE_3}; height: 3px; border-radius: 2px; }}
QSlider::handle:horizontal {{
    background: {TEXT_SECONDARY}; width: 10px; margin: -5px 0; border-radius: 5px;
}}
QSlider::handle:horizontal:hover {{ background: {ACCENT}; }}
QSlider::sub-page:horizontal {{ background: {ACCENT_DIM}; border-radius: 2px; }}

/* ---------- Splitter ---------- */
QSplitter::handle {{ background: {BORDER_SUBTLE}; }}
QSplitter::handle:horizontal {{ width: 1px; }}
QSplitter::handle:vertical {{ height: 1px; }}

/* ---------- Scrollbar ---------- */
QScrollBar:vertical {{ background: transparent; width: 9px; margin: 0; }}
QScrollBar::handle:vertical {{ background: {BORDER_STRONG}; border-radius: {R_SM}; min-height: 28px; }}
QScrollBar::handle:vertical:hover {{ background: #46505f; }}
QScrollBar:horizontal {{ background: transparent; height: 9px; margin: 0; }}
QScrollBar::handle:horizontal {{ background: {BORDER_STRONG}; border-radius: {R_SM}; min-width: 28px; }}
QScrollBar::add-line, QScrollBar::sub-line {{ height: 0; width: 0; }}
QScrollBar::add-page, QScrollBar::sub-page {{ background: transparent; }}

/* ---------- StatusBar ---------- */
QStatusBar {{ background: {SURFACE_1}; color: {TEXT_TERTIARY}; border-top: 1px solid {BORDER_SUBTLE}; font-size: {FS_MICRO}; }}
QStatusBar::item {{ border: none; }}

/* ---------- Checkbox ---------- */
QCheckBox {{ color: {TEXT_SECONDARY}; spacing: 7px; }}
QCheckBox::indicator {{
    width: 14px; height: 14px; border-radius: {R_XS};
    border: 1px solid {BORDER_STRONG}; background: {SURFACE_2};
}}
QCheckBox::indicator:checked {{ background: {ACCENT_DIM}; border-color: {ACCENT}; }}
QCheckBox::indicator:disabled {{ border-color: {BORDER_SUBTLE}; background: {SURFACE_1}; }}

/* ---------- Tooltip ---------- */
QToolTip {{
    background: {SURFACE_3}; color: {TEXT_PRIMARY};
    border: 1px solid {BORDER_STRONG};
    padding: 5px 8px; font-size: {FS_MICRO};
}}

/* ---------- Menu ---------- */
QMenu {{
    background: {SURFACE_2}; color: {TEXT_PRIMARY};
    border: 1px solid {BORDER_STRONG}; padding: 4px;
}}
QMenu::item {{ padding: 6px 18px; border-radius: {R_XS}; }}
QMenu::item:selected {{ background: {ACTION_WASH}; color: {ACTION_BASE}; }}
QMenu::separator {{ height: 1px; background: {BORDER_SUBTLE}; margin: 4px 8px; }}

/* ---------- Dialog ---------- */
QMessageBox {{ background: {SURFACE_1}; }}
QScrollArea {{ border: none; background: transparent; }}
"""

# ============ 本仓追加：工作台专用组件（只引用上面的常量）============
EXTRA_QSS = f"""

/* ---------- 页面切换（按钮归 Action 蓝） ---------- */
QPushButton#PageTab {{
    background: transparent; color: {TEXT_TERTIARY};
    border: 1px solid transparent; border-radius: {R_SM};
    padding: 7px 18px; font-weight: 500;
}}
QPushButton#PageTab:hover {{ color: {TEXT_SECONDARY}; background: {SURFACE_2}; }}
QPushButton#PageTab:checked {{
    color: {ACTION_BASE}; background: {ACTION_WASH}; border-color: {ACTION_LINE};
}}
QPushButton#PageTab:disabled {{ color: {TEXT_DISABLED}; background: transparent; }}

/* ---------- 进度条（数据归 Signal 金） ---------- */
QProgressBar {{
    background: {SURFACE_3}; border: 1px solid {BORDER_SUBTLE}; border-radius: {R_SM};
    height: 8px; text-align: center; color: {TEXT_TERTIARY}; font-size: {FS_MICRO};
}}
QProgressBar::chunk {{ background: {ACCENT_DIM}; border-radius: 2px; }}

/* ---------- 分区标题与说明 ---------- */
QLabel#Hint {{ color: {TEXT_TERTIARY}; font-size: {FS_SMALL}; }}
QLabel#Mono {{ font-family: {MONO_FONT}; color: {TEXT_SECONDARY}; font-size: {FS_SMALL}; }}
QLabel#BadgeOk {{ background: {SURFACE_2}; color: {OK}; border: 1px solid {BORDER_STRONG};
                  border-radius: {R_PILL}; padding: 3px 10px; font-size: {FS_MICRO}; }}
QLabel#BadgeWarn {{ background: {SURFACE_2}; color: {WARNING}; border: 1px solid {BORDER_STRONG};
                    border-radius: {R_PILL}; padding: 3px 10px; font-size: {FS_MICRO}; }}

/* ---------- 轨道勾选行 ---------- */
QCheckBox#Track {{ color: {TEXT_PRIMARY}; spacing: 7px; padding: 2px 0; }}
QCheckBox#Track:disabled {{ color: {TEXT_SECONDARY}; }}
/* 运行中控件被禁用时，勾选态必须仍然看得出来，否则会误读成「轨道被取消」 */
QCheckBox::indicator:checked:disabled {{ background: {ACCENT_DIM}; border-color: {BORDER_STRONG}; }}

/* ---------- 列表为空时的占位 ---------- */
QLabel#Empty {{ color: {TEXT_TERTIARY}; font-size: {FS_BODY}; }}

/* ---------- 数字输入的禁用态（视频模式下「数量」不可用） ---------- */
QSpinBox:disabled, QDoubleSpinBox:disabled {{
    color: {TEXT_DISABLED}; background: {SURFACE_1}; border-color: {BORDER_SUBTLE};
}}
"""