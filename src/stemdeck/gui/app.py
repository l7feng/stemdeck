# -*- coding: utf-8 -*-
"""分轨台 · 主界面。

页面切换决定可选引擎，引擎决定输出轨道与采样率；推理在 worker 线程里跑。
界面层不出现任何色值字面量，颜色全部来自 idw_theme（design-system 的 vendored 副本）。
"""
import os
import shutil
import subprocess
import sys
import time

import torch
import torchaudio as ta
from PySide6 import QtCore, QtGui, QtWidgets

from .. import __version__, engines, fftfix, registry
from .idw_theme import EXTRA_QSS, QSS
from .worker import Job, SeparationWorker

AUDIO_EXT = {".wav", ".mp3", ".flac", ".m4a", ".aac", ".ogg", ".wma",
             ".aiff", ".aif", ".opus", ".mp4", ".mkv", ".mov", ".avi", ".mxf"}

ICON_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                         "assets", "app.ico")

PAGE_ORDER = ("film", "music")
PAGE_LABEL = {"film": "影视 · 对白 / 音乐 / 音效", "music": "音乐 · 人声 / 伴奏"}


def is_audio(path):
    return os.path.splitext(path)[1].lower() in AUDIO_EXT


def scan_dir(path):
    out = []
    for root, _dirs, files in os.walk(path):
        for f in sorted(files):
            p = os.path.join(root, f)
            if is_audio(p):
                out.append(p)
    return out


def probe_duration(path):
    """先用 torchaudio 读头；读不了（mp4/mov 等容器）再用 ffprobe。"""
    try:
        info = ta.info(path)
        if info.sample_rate:
            return info.num_frames / float(info.sample_rate)
    except Exception:
        pass
    ffprobe = shutil.which("ffprobe")
    if not ffprobe:
        return None
    try:
        out = subprocess.run(
            [ffprobe, "-v", "error", "-show_entries", "format=duration",
             "-of", "csv=p=0", path],
            capture_output=True, text=True, timeout=60,
            creationflags=0x08000000 if os.name == "nt" else 0)
        return float(out.stdout.strip())
    except Exception:
        return None


class JobBridge(QtCore.QObject):
    """把任务从界面线程投到 worker 线程。用信号而不是 invokeMethod，失败能看见。"""
    request = QtCore.Signal(object)


class DropTable(QtWidgets.QTableWidget):
    files_dropped = QtCore.Signal(list)

    def __init__(self, parent=None):
        super().__init__(0, 3, parent)
        self.setAcceptDrops(True)
        self.setDragDropMode(QtWidgets.QAbstractItemView.DropOnly)
        self.setSelectionBehavior(QtWidgets.QAbstractItemView.SelectRows)
        self.setSelectionMode(QtWidgets.QAbstractItemView.ExtendedSelection)
        self.setEditTriggers(QtWidgets.QAbstractItemView.NoEditTriggers)
        self.setAlternatingRowColors(True)
        self.verticalHeader().setVisible(False)
        self.setHorizontalHeaderLabels(["文件", "时长", "状态"])
        hdr = self.horizontalHeader()
        hdr.setSectionResizeMode(0, QtWidgets.QHeaderView.Stretch)
        hdr.setSectionResizeMode(1, QtWidgets.QHeaderView.ResizeToContents)
        hdr.setSectionResizeMode(2, QtWidgets.QHeaderView.ResizeToContents)
        self.setShowGrid(False)

    def _paths_from(self, mime):
        paths = []
        for url in mime.urls():
            p = url.toLocalFile()
            if not p:
                continue
            if os.path.isdir(p):
                paths.extend(scan_dir(p))
            elif is_audio(p):
                paths.append(p)
        return paths

    def dragEnterEvent(self, event):
        if event.mimeData().hasUrls():
            event.acceptProposedAction()

    def dragMoveEvent(self, event):
        if event.mimeData().hasUrls():
            event.acceptProposedAction()

    def dropEvent(self, event):
        paths = self._paths_from(event.mimeData())
        if paths:
            self.files_dropped.emit(paths)
        event.acceptProposedAction()


class MainWindow(QtWidgets.QMainWindow):
    def __init__(self, files=None, out_dir=None, page="film", model_id=None,
                 device="cuda"):
        super().__init__()
        self.setWindowTitle("分轨台 %s" % __version__)
        if os.path.isfile(ICON_PATH):
            self.setWindowIcon(QtGui.QIcon(ICON_PATH))
        self.resize(1080, 760)
        self.setAcceptDrops(True)

        self._rows = {}                 # 路径 → 行号
        self._running = False
        self._file_index = 0
        self._file_total = 0
        self._t_start = 0.0

        self._models = {m["id"]: m for m in engines.describe()}
        self._build_ui()
        self._setup_worker()
        self._apply_page(page, model_id)
        self._apply_device(device)

        if out_dir:
            self.out_edit.setText(out_dir)
        if files:
            self.add_files(files)

    # ------------------------------------------------------------------
    # 界面搭建
    # ------------------------------------------------------------------
    def _build_ui(self):
        central = QtWidgets.QWidget()
        self.setCentralWidget(central)
        root = QtWidgets.QVBoxLayout(central)
        root.setContentsMargins(16, 12, 16, 12)
        root.setSpacing(12)

        root.addWidget(self._build_topbar())
        body = QtWidgets.QHBoxLayout()
        body.setSpacing(12)
        body.addWidget(self._build_engine_card(), 0)
        body.addWidget(self._build_files_card(), 1)
        root.addLayout(body, 1)
        root.addWidget(self._build_bottom())

    def _build_topbar(self):
        bar = QtWidgets.QFrame()
        bar.setObjectName("Topbar")
        lay = QtWidgets.QHBoxLayout(bar)
        lay.setContentsMargins(12, 8, 12, 8)
        lay.setSpacing(12)

        title = QtWidgets.QLabel("分轨台")
        title.setObjectName("Title")
        lay.addWidget(title)

        sub = QtWidgets.QLabel("7F-IDW · %s" % __version__)
        sub.setObjectName("Subtitle")
        lay.addWidget(sub)

        lay.addSpacing(16)
        self.page_buttons = {}
        for page in PAGE_ORDER:
            btn = QtWidgets.QPushButton(PAGE_LABEL[page])
            btn.setObjectName("PageTab")
            btn.setCheckable(True)
            btn.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
            btn.clicked.connect(lambda _c, p=page: self._apply_page(p))
            self.page_buttons[page] = btn
            lay.addWidget(btn)

        # 音效生成是另一类任务（文字/视频 → 音效），单开一个窗口
        self.btn_sfx = QtWidgets.QPushButton("音效生成")
        self.btn_sfx.setObjectName("PageTab")
        self.btn_sfx.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
        self.btn_sfx.clicked.connect(self.open_sfx)
        lay.addWidget(self.btn_sfx)

        lay.addStretch(1)
        self.badge_device = QtWidgets.QLabel("")
        self.badge_device.setObjectName("Badge")
        lay.addWidget(self.badge_device)
        self.badge_fft = QtWidgets.QLabel("")
        lay.addWidget(self.badge_fft)
        self._refresh_badges()
        return bar

    def _build_engine_card(self):
        card = QtWidgets.QFrame()
        card.setObjectName("Card")
        card.setFixedWidth(300)
        lay = QtWidgets.QVBoxLayout(card)
        lay.setContentsMargins(12, 12, 12, 12)
        lay.setSpacing(8)

        lay.addWidget(self._section("引擎"))
        self.engine_combo = QtWidgets.QComboBox()
        self.engine_combo.currentIndexChanged.connect(self._on_engine_changed)
        lay.addWidget(self.engine_combo)

        self.engine_hint = QtWidgets.QLabel("")
        self.engine_hint.setObjectName("Hint")
        self.engine_hint.setWordWrap(True)
        lay.addWidget(self.engine_hint)

        lay.addSpacing(4)
        lay.addWidget(self._section("输出轨道"))
        self.track_box = QtWidgets.QVBoxLayout()
        self.track_box.setSpacing(4)
        lay.addLayout(self.track_box)
        self.track_checks = {}

        lay.addSpacing(4)
        lay.addWidget(self._section("设备"))
        self.device_combo = QtWidgets.QComboBox()
        self.device_combo.addItem("GPU（CUDA）", "cuda")
        self.device_combo.addItem("CPU", "cpu")
        lay.addWidget(self.device_combo)

        self.sr_label = QtWidgets.QLabel("")
        self.sr_label.setObjectName("Mono")
        lay.addWidget(self.sr_label)

        lay.addStretch(1)
        note = QtWidgets.QLabel("输出保持引擎原生采样率，不做静默重采样。")
        note.setObjectName("Hint")
        note.setWordWrap(True)
        lay.addWidget(note)
        return card

    def _build_files_card(self):
        card = QtWidgets.QFrame()
        card.setObjectName("Card")
        lay = QtWidgets.QVBoxLayout(card)
        lay.setContentsMargins(12, 12, 12, 12)
        lay.setSpacing(8)

        head = QtWidgets.QHBoxLayout()
        head.addWidget(self._section("输入文件"))
        head.addStretch(1)
        self.btn_add = QtWidgets.QPushButton("添加文件")
        self.btn_add.clicked.connect(self._pick_files)
        self.btn_dir = QtWidgets.QPushButton("添加文件夹")
        self.btn_dir.clicked.connect(self._pick_dir)
        self.btn_remove = QtWidgets.QPushButton("移除选中")
        self.btn_remove.clicked.connect(self._remove_selected)
        self.btn_clear = QtWidgets.QPushButton("清空")
        self.btn_clear.clicked.connect(self._clear_files)
        for b in (self.btn_add, self.btn_dir, self.btn_remove, self.btn_clear):
            b.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
            head.addWidget(b)
        lay.addLayout(head)

        self.table = DropTable()
        self.table.files_dropped.connect(self.add_files)
        lay.addWidget(self.table, 1)

        self.empty_label = QtWidgets.QLabel("把音频或文件夹拖到这里，或用上方按钮添加")
        self.empty_label.setObjectName("Empty")
        self.empty_label.setAlignment(QtCore.Qt.AlignCenter)
        lay.addWidget(self.empty_label)

        out_row = QtWidgets.QHBoxLayout()
        out_row.addWidget(self._section("输出目录"))
        self.out_edit = QtWidgets.QLineEdit()
        self.out_edit.setPlaceholderText("留空则写到输入文件同级的 stemdeck_out")
        out_row.addWidget(self.out_edit, 1)
        self.btn_browse = QtWidgets.QPushButton("浏览")
        self.btn_browse.clicked.connect(self._pick_out)
        self.btn_open = QtWidgets.QPushButton("打开")
        self.btn_open.clicked.connect(self._open_out)
        for b in (self.btn_browse, self.btn_open):
            b.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
            out_row.addWidget(b)
        lay.addLayout(out_row)
        return card

    def _build_bottom(self):
        box = QtWidgets.QFrame()
        box.setObjectName("Card")
        lay = QtWidgets.QVBoxLayout(box)
        lay.setContentsMargins(12, 12, 12, 12)
        lay.setSpacing(8)

        ctl = QtWidgets.QHBoxLayout()
        self.btn_start = QtWidgets.QPushButton("开始分离")
        self.btn_start.setObjectName("Primary")
        self.btn_start.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
        self.btn_start.clicked.connect(self.start)
        self.btn_stop = QtWidgets.QPushButton("停止")
        self.btn_stop.setObjectName("Danger")
        self.btn_stop.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
        self.btn_stop.setEnabled(False)
        self.btn_stop.clicked.connect(self.stop)
        self.status_label = QtWidgets.QLabel("就绪")
        self.status_label.setObjectName("Mono")
        ctl.addWidget(self.btn_start)
        ctl.addWidget(self.btn_stop)
        ctl.addSpacing(8)
        ctl.addWidget(self.status_label, 1)
        lay.addLayout(ctl)

        self.progress = QtWidgets.QProgressBar()
        self.progress.setRange(0, 1000)
        self.progress.setValue(0)
        self.progress.setTextVisible(False)
        lay.addWidget(self.progress)

        self.log = QtWidgets.QPlainTextEdit()
        self.log.setReadOnly(True)
        self.log.setMaximumBlockCount(2000)
        self.log.setMinimumHeight(150)
        lay.addWidget(self.log, 1)
        return box

    @staticmethod
    def _section(text):
        lab = QtWidgets.QLabel(text)
        lab.setObjectName("SectionTitle")
        return lab

    def _setup_worker(self):
        self.thread = QtCore.QThread(self)
        self.worker = SeparationWorker()
        self.worker.moveToThread(self.thread)
        self.bridge = JobBridge()
        self.bridge.request.connect(self.worker.run_job)
        self.worker.log.connect(self.append_log)
        self.worker.file_state.connect(self._on_file_state)
        self.worker.progress.connect(self._on_progress)
        self.worker.finished.connect(self._on_finished)
        self.thread.start()

    # ------------------------------------------------------------------
    # 状态与页面
    # ------------------------------------------------------------------
    def _refresh_badges(self):
        # 闸门与 worker._op_info 同口径：is_available() 为真但 device_count() 为 0
        # 时，get_device_name(0) 会直接抛异常。
        cuda = bool(torch.cuda.is_available() and torch.cuda.device_count() > 0)
        if cuda:
            self.badge_device.setText("GPU · %s" % torch.cuda.get_device_name(0))
        else:
            self.badge_device.setText("仅 CPU")
        if fftfix.status():
            self.badge_fft.setText("FFT 补丁已装")
            self.badge_fft.setObjectName("BadgeOk")
        else:
            self.badge_fft.setText("FFT 补丁未装")
            self.badge_fft.setObjectName("BadgeWarn")

    def _apply_page(self, page, model_id=None):
        if page not in PAGE_ORDER:
            page = "film"
        self.page = page
        for p, btn in self.page_buttons.items():
            btn.setChecked(p == page)

        self.engine_combo.blockSignals(True)
        self.engine_combo.clear()
        ids = [m["id"] for m in self._models.values() if m["page"] == engines.PAGE_TITLES[page]]
        for mid in ids:
            self.engine_combo.addItem(self._models[mid]["title"], mid)
        self.engine_combo.blockSignals(False)

        if model_id and model_id in ids:
            self.engine_combo.setCurrentIndex(ids.index(model_id))
        self._on_engine_changed()

    def _on_engine_changed(self):
        mid = self.engine_combo.currentData()
        if not mid:
            return
        info = self._models.get(mid, {})
        self.current_model = mid

        while self.track_box.count():
            item = self.track_box.takeAt(0)
            w = item.widget()
            if w:
                w.deleteLater()
        self.track_checks = {}
        for t in info.get("tracks", []):
            key, _, label = t.partition("(")
            label = label.rstrip(")") or key
            en = key[:1].upper() + key[1:]
            chk = QtWidgets.QCheckBox("%s（%s）" % (label, en))
            chk.setObjectName("Track")
            chk.setChecked(True)
            chk.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
            self.track_checks[key] = chk
            self.track_box.addWidget(chk)

        sr = info.get("sample_rate")
        self.sr_label.setText("输出 %s Hz · %d 轨" % (sr, len(info.get("tracks", []))))
        missing = info.get("missing") or []
        if missing:
            self.engine_hint.setText("缺件：" + "；".join(missing))
        else:
            self.engine_hint.setText("权重就绪 · %s" % info.get("engine", ""))

    def _apply_device(self, device):
        idx = self.device_combo.findData(device)
        self.device_combo.setCurrentIndex(idx if idx >= 0 else 0)

    def open_sfx(self):
        """音效生成窗口：开着就提到前面，关掉后下次重建（旧线程已停）。"""
        win = getattr(self, "_sfx_win", None)
        if win is not None:
            try:
                win.show()
                win.raise_()
                win.activateWindow()
                return
            except RuntimeError:            # C++ 对象已销毁
                self._sfx_win = None
        from .sfx import SfxWindow

        self._sfx_win = SfxWindow(device=self.device_combo.currentData())
        self._sfx_win.destroyed.connect(self._forget_sfx)
        self._sfx_win.show()

    def _forget_sfx(self, *_):
        self._sfx_win = None

    # ------------------------------------------------------------------
    # 文件与输出
    # ------------------------------------------------------------------
    def add_files(self, paths):
        added = 0
        for p in paths:
            p = os.path.abspath(p)
            if p in self._rows or not os.path.isfile(p):
                continue
            row = self.table.rowCount()
            self.table.insertRow(row)
            name = QtWidgets.QTableWidgetItem(os.path.basename(p))
            name.setToolTip(p)
            dur = probe_duration(p)
            dur_item = QtWidgets.QTableWidgetItem(
                "%.1f s" % dur if dur else "—")
            dur_item.setTextAlignment(QtCore.Qt.AlignRight | QtCore.Qt.AlignVCenter)
            self.table.setItem(row, 0, name)
            self.table.setItem(row, 1, dur_item)
            self.table.setItem(row, 2, QtWidgets.QTableWidgetItem("待处理"))
            self._rows[p] = row
            added += 1
        if added:
            self.append_log("已添加 %d 个文件，共 %d 个" % (added, len(self._rows)))
        self._refresh_empty()

    def _refresh_empty(self):
        self.empty_label.setVisible(self.table.rowCount() == 0)

    def _pick_files(self):
        files, _ = QtWidgets.QFileDialog.getOpenFileNames(
            self, "选择音频或视频", "", "媒体文件 (*.*)")
        if files:
            self.add_files(files)

    def _pick_dir(self):
        d = QtWidgets.QFileDialog.getExistingDirectory(self, "选择文件夹")
        if d:
            self.add_files(scan_dir(d))

    def _remove_selected(self):
        rows = sorted({i.row() for i in self.table.selectedIndexes()}, reverse=True)
        paths = [p for p, r in self._rows.items() if r in rows]
        for p in paths:
            self.table.removeRow(self._rows.pop(p))
        self._reindex()
        self._refresh_empty()

    def _clear_files(self):
        self.table.setRowCount(0)
        self._rows.clear()
        self._refresh_empty()

    def _reindex(self):
        self._rows = {}
        for r in range(self.table.rowCount()):
            item = self.table.item(r, 0)
            if item:
                self._rows[item.toolTip()] = r

    def _pick_out(self):
        d = QtWidgets.QFileDialog.getExistingDirectory(self, "选择输出目录")
        if d:
            self.out_edit.setText(d)

    def _out_dir(self):
        d = self.out_edit.text().strip()
        if d:
            return os.path.abspath(d)
        first = next(iter(self._rows), None)
        if first:
            return os.path.join(os.path.dirname(first), "stemdeck_out")
        return os.path.abspath("stemdeck_out")

    def _open_out(self):
        d = self._out_dir()
        if os.path.isdir(d):
            os.startfile(d)
        else:
            self.append_log("输出目录还不存在：%s" % d)

    # ------------------------------------------------------------------
    # 运行
    # ------------------------------------------------------------------
    def start(self):
        if self._running:
            return
        if not self._rows:
            self.append_log("先添加文件。")
            return
        tracks = [k for k, c in self.track_checks.items() if c.isChecked()]
        if not tracks:
            self.append_log("至少勾选一条输出轨道。")
            return

        job = Job(
            model_id=self.current_model,
            device=self.device_combo.currentData(),
            files=list(self._rows.keys()),
            out_dir=self._out_dir(),
            tracks=tracks,
            row_of=dict(self._rows),
        )
        for r in range(self.table.rowCount()):
            self.table.item(r, 2).setText("排队中")

        self._running = True
        self._file_total = len(job.files)
        self._file_index = 0
        self._t_start = time.time()
        self.progress.setValue(0)
        self.status_label.setText("准备中…")
        self._set_enabled(False)
        self.append_log("开始：%s，%d 个文件，输出 %s"
                        % (self.engine_combo.currentText(), len(job.files), job.out_dir))
        self.bridge.request.emit(job)

    def stop(self):
        if self._running:
            self.worker.request_cancel()
            self.status_label.setText("正在停止…")
            self.btn_stop.setEnabled(False)

    def _set_enabled(self, on):
        for w in (self.btn_start, self.btn_add, self.btn_dir, self.btn_remove,
                  self.btn_clear, self.btn_browse, self.engine_combo, self.device_combo):
            w.setEnabled(on)
        for b in self.page_buttons.values():
            b.setEnabled(on)
        self.btn_sfx.setEnabled(on)      # 分离占着显存时不开第二个窗口
        for c in self.track_checks.values():
            c.setEnabled(on)
        self.btn_stop.setEnabled(not on)

    def _on_file_state(self, row, text):
        if 0 <= row < self.table.rowCount():
            self.table.item(row, 2).setText(text)
        if text == "处理中":
            self._file_index = row

    def _on_progress(self, row, done, total):
        if not self._running or not total:
            return
        per_file = done / float(total)
        overall = (self._file_index + per_file) / max(self._file_total, 1)
        self.progress.setValue(int(overall * 1000))
        elapsed = time.time() - self._t_start
        self.status_label.setText(
            "文件 %d/%d · 块 %d/%d · %d%% · 已用 %.0f s"
            % (min(self._file_index + 1, self._file_total), self._file_total,
               done, total, int(overall * 100), elapsed))

    def _on_finished(self, ok, message):
        self._running = False
        self._set_enabled(True)
        self.status_label.setText(message)
        if ok:
            self.progress.setValue(1000)
        self.append_log(message)
        if os.environ.get("STEMDECK_AUTOCLOSE") == "1":
            QtCore.QTimer.singleShot(1500, self.close)

    def append_log(self, text):
        self.log.appendPlainText("%s  %s" % (time.strftime("%H:%M:%S"), text))

    # ------------------------------------------------------------------
    def dragEnterEvent(self, event):
        if event.mimeData().hasUrls():
            event.acceptProposedAction()

    def dropEvent(self, event):
        paths = []
        for url in event.mimeData().urls():
            p = url.toLocalFile()
            if os.path.isdir(p):
                paths.extend(scan_dir(p))
            elif is_audio(p):
                paths.append(p)
        if paths:
            self.add_files(paths)
        event.acceptProposedAction()

    def closeEvent(self, event):
        if self._running:
            self.worker.request_cancel()
            self.thread.quit()
            self.thread.wait(3000)
        else:
            self.thread.quit()
            self.thread.wait(1000)
        super().closeEvent(event)


def run(files=None, out_dir=None, page="film", model_id=None, device="cuda"):
    fftfix.install()
    app = QtWidgets.QApplication.instance() or QtWidgets.QApplication(sys.argv)
    if os.path.isfile(ICON_PATH):
        app.setWindowIcon(QtGui.QIcon(ICON_PATH))     # 任务栏也用同一枚图标
    app.setStyleSheet(QSS + EXTRA_QSS)
    win = MainWindow(files=files, out_dir=out_dir, page=page, model_id=model_id,
                     device=device)
    win.show()
    if os.environ.get("STEMDECK_AUTOSTART") == "1":
        QtCore.QTimer.singleShot(1500, win.start)
    return app.exec()
