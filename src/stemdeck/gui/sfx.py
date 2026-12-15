# -*- coding: utf-8 -*-
"""音效生成 · Woosh 独立窗口。

和分轨台分开成一个窗口，因为它不是「吃混音吐分轨」：
输入是文字或视频，输出是全新的音效，参数也只有提示词 / 数量 / 引导强度。
推理跑在 Woosh 自己的 Python 3.12 环境里（见 sfx.bridge），
界面线程只收发事件，绝不加载两个 torch。

色值全部来自 idw_theme，这里不写字面量。
"""
import os
import subprocess
import sys
import time
from dataclasses import dataclass

from PySide6 import QtCore, QtGui, QtWidgets

try:                                    # 试听用；缺了也不影响生成
    from PySide6.QtMultimedia import QAudioOutput, QMediaPlayer
    HAS_AUDIO = True
except Exception:                       # pragma: no cover
    HAS_AUDIO = False

from .. import __version__, sfx
from ..sfx import catalog

ICON_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                         "assets", "app.ico")

VIDEO_EXT = (".mp4", ".mov", ".mkv", ".avi", ".mxf", ".webm")
SETTINGS = ("7F-IDW", "StemDeck-SFX")


def default_out_dir():
    # 产物落软件数据根的 clips/ 下；D: 不可用时退回「文档」。
    d = os.path.join("D:\\", "Apps", "stemdeck", "clips", "音效生成")
    if not os.path.isdir("D:\\"):
        d = os.path.join(os.path.expanduser("~"), "Documents", "StemDeck 音效")
    return d


# ----------------------------------------------------------------------
# 任务与后台线程
# ----------------------------------------------------------------------
@dataclass
class SfxJob:
    op: str = "gen"          # gen | translate
    model_id: str = ""
    prompt: str = ""
    batch: int = 1
    cfg: float = 4.5
    seed: int = -1
    out_dir: str = ""
    prefix: str = "sfx"
    video: str = ""
    start: float = 0.0
    device: str = "cuda"
    text: str = ""


class Runner(QtCore.QObject):
    """在后台线程里驱动 Woosh 子进程。桥对象在这里创建，跟着线程走。"""

    event = QtCore.Signal(object)
    finished = QtCore.Signal(bool, str)

    def __init__(self):
        super().__init__()
        self.bridge = None
        self._cancel = False

    def request_cancel(self):
        self._cancel = True
        if self.bridge is not None:
            self.bridge.cancel()

    def _emit(self, ev):
        self.event.emit(ev)

    @QtCore.Slot(object)
    def run(self, job):
        self._cancel = False
        try:
            if self.bridge is None:
                self.bridge = sfx.SfxBridge()
            if job.op == "translate":
                self.bridge.translate(job.text, on_event=self._emit)
                self.finished.emit(True, "就绪")
                return

            if not self.bridge.alive:
                self._emit({"ev": "stage", "stage": "boot", "msg": "拉起 Woosh 推理进程…"})
                hello = self.bridge.start()
                self._emit(hello)

            done = {}

            def on_event(ev):
                if ev.get("ev") == "done":
                    done.update(ev)
                self._emit(ev)

            self._emit({"ev": "stage", "stage": "load", "msg": "准备模型…"})
            self.bridge.load(job.model_id, device=job.device, on_event=self._emit)

            params = dict(prompt=job.prompt, batch=job.batch, cfg=job.cfg,
                          seed=job.seed, out_dir=job.out_dir, prefix=job.prefix,
                          device=job.device)
            if job.video:
                params.update(video=job.video, start=job.start)
            self._emit({"ev": "stage", "stage": "gen", "msg": "生成中…"})
            self.bridge.generate(job.model_id, on_event=on_event, **params)
            self.finished.emit(True, "完成：%d 条，用时 %.1f s"
                               % (done.get("count", 0), done.get("seconds", 0.0)))
        except sfx.SfxCancelled:
            self._emit({"ev": "log", "msg": "已停止；模型已卸载，下次生成会重新加载。"})
            self.finished.emit(False, "已停止")
        except sfx.SfxError as exc:
            self._emit({"ev": "log", "msg": "出错：%s" % exc.message})
            if exc.traceback_text:
                self._emit({"ev": "log", "msg": exc.traceback_text.strip()})
            if exc.hint:
                self._emit({"ev": "log", "msg": "提示：%s" % exc.hint})
            self.finished.emit(False, "出错：%s" % exc.message)
        except Exception as exc:        # 界面要看到原因
            import traceback
            self._emit({"ev": "log", "msg": "出错：%s" % exc})
            self._emit({"ev": "log", "msg": traceback.format_exc().strip()})
            self.finished.emit(False, "出错：%s" % exc)


# ----------------------------------------------------------------------
# 窗口
# ----------------------------------------------------------------------
class SfxWindow(QtWidgets.QMainWindow):
    job_requested = QtCore.Signal(object)

    def __init__(self, model_id=None, prompt=None, out_dir=None, mode="t2a",
                 device="cuda"):
        super().__init__()
        self.setWindowTitle("音效生成 · 分轨台 %s" % __version__)
        if os.path.isfile(ICON_PATH):
            self.setWindowIcon(QtGui.QIcon(ICON_PATH))
        # 关掉就销毁：下次点「音效生成」重建一个，避免用到已经停掉的线程
        self.setAttribute(QtCore.Qt.WA_DeleteOnClose, True)
        self.resize(1180, 820)

        self._rows = []
        self._running = False
        self._t0 = 0.0
        self.mode = mode if mode in ("t2a", "v2a") else "t2a"
        self._catalog = catalog.describe()

        self._saved = self._read_settings()
        self._build_ui()
        self._setup_runner()
        self._restore(saved_model=model_id, prompt=prompt, out_dir=out_dir,
                     device=device)

    # -- 设置持久化 ------------------------------------------------------
    @staticmethod
    def _read_settings():
        s = QtCore.QSettings(*SETTINGS)
        return {
            "out_dir": s.value("out_dir", "") or "",
            "device": s.value("device", "cuda") or "cuda",
            "cfg": float(s.value("cfg", 4.5) or 4.5),
            "batch": int(s.value("batch", 2) or 2),
            "model": s.value("model", "") or "",
        }

    def _save_settings(self):
        s = QtCore.QSettings(*SETTINGS)
        s.setValue("out_dir", self.out_edit.text().strip())
        s.setValue("device", self.device_combo.currentData() or "cuda")
        s.setValue("cfg", self.cfg_spin.value())
        s.setValue("batch", self.batch_spin.value())
        s.setValue("model", self.model_combo.currentData() or "")

    # ------------------------------------------------------------------
    # 界面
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
        body.addWidget(self._build_left(), 0)
        body.addWidget(self._build_right(), 1)
        root.addLayout(body, 1)
        root.addWidget(self._build_bottom())

    def _build_topbar(self):
        bar = QtWidgets.QFrame()
        bar.setObjectName("Topbar")
        lay = QtWidgets.QHBoxLayout(bar)
        lay.setContentsMargins(12, 8, 12, 8)
        lay.setSpacing(12)

        title = QtWidgets.QLabel("音效生成")
        title.setObjectName("Title")
        lay.addWidget(title)
        sub = QtWidgets.QLabel("Woosh · Sony AI")
        sub.setObjectName("Subtitle")
        lay.addWidget(sub)

        lay.addSpacing(16)
        self.mode_buttons = {}
        for key, label in (("t2a", "文本 → 音效"), ("v2a", "视频 → 音效")):
            btn = QtWidgets.QPushButton(label)
            btn.setObjectName("PageTab")
            btn.setCheckable(True)
            btn.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
            btn.clicked.connect(lambda _c, k=key: self._apply_mode(k))
            self.mode_buttons[key] = btn
            lay.addWidget(btn)

        lay.addStretch(1)
        self.badge_model = QtWidgets.QLabel("模型未加载")
        self.badge_model.setObjectName("Badge")
        lay.addWidget(self.badge_model)
        self.badge_device = QtWidgets.QLabel("GPU")
        self.badge_device.setObjectName("Badge")
        lay.addWidget(self.badge_device)
        return bar

    def _build_left(self):
        card = QtWidgets.QFrame()
        card.setObjectName("Card")
        card.setFixedWidth(368)
        lay = QtWidgets.QVBoxLayout(card)
        lay.setContentsMargins(12, 12, 12, 12)
        lay.setSpacing(8)

        lay.addWidget(self._section("模型"))
        self.model_combo = QtWidgets.QComboBox()
        self.model_combo.currentIndexChanged.connect(self._on_model_changed)
        lay.addWidget(self.model_combo)
        self.model_hint = QtWidgets.QLabel("")
        self.model_hint.setObjectName("Hint")
        self.model_hint.setWordWrap(True)
        lay.addWidget(self.model_hint)

        lay.addSpacing(2)
        lay.addWidget(self._section("描述"))
        lay.addWidget(self._hint("中文描述（可点翻译；模型只吃英文）"))
        self.zh_edit = QtWidgets.QPlainTextEdit()
        self.zh_edit.setPlaceholderText("例：跑车引擎轰鸣，随后快速开走")
        self.zh_edit.setFixedHeight(58)
        lay.addWidget(self.zh_edit)

        self.btn_translate = QtWidgets.QPushButton("翻译成英文 ↓")
        self.btn_translate.setObjectName("Ghost")
        self.btn_translate.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
        self.btn_translate.clicked.connect(self.translate)
        lay.addWidget(self.btn_translate)

        lay.addWidget(self._hint("英文提示词（送给模型的就是这段）"))
        self.en_edit = QtWidgets.QPlainTextEdit()
        self.en_edit.setPlaceholderText(
            "e.g. sportscar engine revving and driving away quickly")
        self.en_edit.setFixedHeight(70)
        lay.addWidget(self.en_edit)

        # 视频模式才显示
        self.video_group = QtWidgets.QWidget()
        vlay = QtWidgets.QVBoxLayout(self.video_group)
        vlay.setContentsMargins(0, 0, 0, 0)
        vlay.setSpacing(6)
        vlay.addWidget(self._section("视频"))
        row = QtWidgets.QHBoxLayout()
        row.setSpacing(6)
        self.video_edit = QtWidgets.QLineEdit()
        self.video_edit.setPlaceholderText("选一个视频，模型按画面配音效")
        row.addWidget(self.video_edit, 1)
        self.btn_video = QtWidgets.QPushButton("选择")
        self.btn_video.clicked.connect(self._pick_video)
        row.addWidget(self.btn_video)
        vlay.addLayout(row)
        srow = QtWidgets.QHBoxLayout()
        srow.setSpacing(6)
        srow.addWidget(self._hint("从第几秒开始（固定取 8 s）"))
        srow.addStretch(1)
        self.start_spin = QtWidgets.QDoubleSpinBox()
        self.start_spin.setRange(0.0, 36000.0)
        self.start_spin.setDecimals(1)
        self.start_spin.setSingleStep(0.5)
        self.start_spin.setSuffix(" s")
        self.start_spin.setFixedWidth(96)
        srow.addWidget(self.start_spin)
        vlay.addLayout(srow)
        lay.addWidget(self.video_group)
        self.video_group.setVisible(False)

        lay.addSpacing(2)
        lay.addWidget(self._section("参数"))
        grid = QtWidgets.QGridLayout()
        grid.setHorizontalSpacing(8)
        grid.setVerticalSpacing(6)

        self.batch_spin = QtWidgets.QSpinBox()
        self.cfg_spin = QtWidgets.QDoubleSpinBox()
        self.seed_spin = QtWidgets.QSpinBox()
        self.device_combo = QtWidgets.QComboBox()
        self.batch_spin.setRange(1, 8)
        self.cfg_spin.setRange(0.0, 9.0)
        self.cfg_spin.setSingleStep(0.1)
        self.seed_spin.setRange(-1, 2147483647)
        self.seed_spin.setValue(-1)
        self.seed_spin.setSpecialValueText("随机")
        self.device_combo.addItem("GPU（CUDA）", "cuda")
        self.device_combo.addItem("CPU", "cpu")
        self.batch_label = self._hint("数量")
        grid.addWidget(self.batch_label, 0, 0)
        grid.addWidget(self.batch_spin, 0, 1)
        grid.addWidget(self._hint("引导强度"), 1, 0)
        grid.addWidget(self.cfg_spin, 1, 1)
        grid.addWidget(self._hint("随机种子"), 2, 0)
        grid.addWidget(self.seed_spin, 2, 1)
        grid.addWidget(self._hint("设备"), 3, 0)
        grid.addWidget(self.device_combo, 3, 1)
        grid.setColumnStretch(1, 1)
        lay.addLayout(grid)

        lay.addSpacing(2)
        lay.addWidget(self._section("输出"))
        orow = QtWidgets.QHBoxLayout()
        orow.setSpacing(6)
        self.out_edit = QtWidgets.QLineEdit()
        self.out_edit.setPlaceholderText("选一个输出目录")
        orow.addWidget(self.out_edit, 1)
        self.btn_out = QtWidgets.QPushButton("浏览")
        self.btn_out.clicked.connect(self._pick_out)
        orow.addWidget(self.btn_out)
        lay.addLayout(orow)
        self.prefix_edit = QtWidgets.QLineEdit()
        self.prefix_edit.setPlaceholderText("文件名前缀")
        self.prefix_edit.setText("sfx")
        lay.addWidget(self.prefix_edit)

        lay.addStretch(1)
        note = QtWidgets.QLabel("时长由模型固定（文本 5 s / 视频 8 s），单声道 48 kHz，"
                                "写 32-bit float WAV；视频模式额外合成带音效的 MP4。")
        note.setObjectName("Hint")
        note.setWordWrap(True)
        lay.addWidget(note)
        return card

    def _build_right(self):
        card = QtWidgets.QFrame()
        card.setObjectName("Card")
        lay = QtWidgets.QVBoxLayout(card)
        lay.setContentsMargins(12, 12, 12, 12)
        lay.setSpacing(8)

        head = QtWidgets.QHBoxLayout()
        head.addWidget(self._section("生成结果"))
        head.addStretch(1)
        self.btn_play = QtWidgets.QPushButton("▶ 试听")
        self.btn_reveal = QtWidgets.QPushButton("定位")
        self.btn_clear = QtWidgets.QPushButton("清空")
        for b in (self.btn_play, self.btn_reveal, self.btn_clear):
            b.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
            head.addWidget(b)
        self.btn_play.clicked.connect(self._play_selected)
        self.btn_reveal.clicked.connect(self._reveal_selected)
        self.btn_clear.clicked.connect(self._clear_rows)
        lay.addLayout(head)

        self.table = QtWidgets.QTableWidget(0, 4)
        self.table.setHorizontalHeaderLabels(["#", "描述", "时长", "文件"])
        self.table.setSelectionBehavior(QtWidgets.QAbstractItemView.SelectRows)
        self.table.setSelectionMode(QtWidgets.QAbstractItemView.SingleSelection)
        self.table.setEditTriggers(QtWidgets.QAbstractItemView.NoEditTriggers)
        self.table.setAlternatingRowColors(True)
        self.table.verticalHeader().setVisible(False)
        self.table.setShowGrid(False)
        hdr = self.table.horizontalHeader()
        hdr.setSectionResizeMode(0, QtWidgets.QHeaderView.ResizeToContents)
        hdr.setSectionResizeMode(1, QtWidgets.QHeaderView.Stretch)
        hdr.setSectionResizeMode(2, QtWidgets.QHeaderView.ResizeToContents)
        hdr.setSectionResizeMode(3, QtWidgets.QHeaderView.Stretch)
        self.table.doubleClicked.connect(lambda _i: self._play_selected())
        lay.addWidget(self.table, 3)

        self.now_label = QtWidgets.QLabel("")
        self.now_label.setObjectName("Mono")
        lay.addWidget(self.now_label)

        self.log = QtWidgets.QPlainTextEdit()
        self.log.setReadOnly(True)
        self.log.setMaximumBlockCount(2000)
        self.log.setMinimumHeight(140)
        lay.addWidget(self.log, 2)
        return card

    def _build_bottom(self):
        box = QtWidgets.QFrame()
        box.setObjectName("Card")
        lay = QtWidgets.QVBoxLayout(box)
        lay.setContentsMargins(12, 12, 12, 12)
        lay.setSpacing(8)

        ctl = QtWidgets.QHBoxLayout()
        self.btn_generate = QtWidgets.QPushButton("开始生成")
        self.btn_generate.setObjectName("Primary")
        self.btn_generate.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
        self.btn_generate.clicked.connect(self.start)
        self.btn_stop = QtWidgets.QPushButton("停止")
        self.btn_stop.setObjectName("Danger")
        self.btn_stop.setCursor(QtGui.QCursor(QtCore.Qt.PointingHandCursor))
        self.btn_stop.setEnabled(False)
        self.btn_stop.clicked.connect(self.stop)
        self.status_label = QtWidgets.QLabel("就绪")
        self.status_label.setObjectName("Mono")
        ctl.addWidget(self.btn_generate)
        ctl.addWidget(self.btn_stop)
        ctl.addSpacing(8)
        ctl.addWidget(self.status_label, 1)
        lay.addLayout(ctl)

        self.progress = QtWidgets.QProgressBar()
        self.progress.setRange(0, 1000)
        self.progress.setValue(0)
        self.progress.setTextVisible(False)
        lay.addWidget(self.progress)
        return box

    @staticmethod
    def _section(text):
        lab = QtWidgets.QLabel(text)
        lab.setObjectName("SectionTitle")
        return lab

    @staticmethod
    def _hint(text):
        lab = QtWidgets.QLabel(text)
        lab.setObjectName("Hint")
        return lab

    # ------------------------------------------------------------------
    def _setup_runner(self):
        self.thread = QtCore.QThread(self)
        self.runner = Runner()
        self.runner.moveToThread(self.thread)
        self.job_requested.connect(self.runner.run)
        self.runner.event.connect(self._on_event)
        self.runner.finished.connect(self._on_finished)
        self.thread.start()

        self.player = None
        if HAS_AUDIO:
            self.audio_out = QAudioOutput(self)
            self.player = QMediaPlayer(self)
            self.player.setAudioOutput(self.audio_out)
            self.player.playbackStateChanged.connect(self._on_play_state)

        self._ticker = QtCore.QTimer(self)
        self._ticker.setInterval(250)
        self._ticker.timeout.connect(self._tick)

    def _restore(self, saved_model=None, prompt=None, out_dir=None, device="cuda"):
        self.cfg_spin.setValue(self._saved["cfg"])
        self.batch_spin.setValue(self._saved["batch"])
        idx = self.device_combo.findData(device if device else self._saved["device"])
        if idx < 0:
            idx = self.device_combo.findData(self._saved["device"])
        self.device_combo.setCurrentIndex(idx if idx >= 0 else 0)
        self.out_edit.setText(out_dir or self._saved["out_dir"] or default_out_dir())
        if prompt:
            self.en_edit.setPlainText(prompt)

        want = saved_model or self._saved["model"]
        mode = self.mode
        if want:
            row = next((r for r in self._catalog if r["id"] == want), None)
            if row:
                mode = row["kind"]
        self._apply_mode(mode, prefer=want)

    # ------------------------------------------------------------------
    # 模式与模型
    # ------------------------------------------------------------------
    def _apply_mode(self, mode, prefer=None):
        if mode not in ("t2a", "v2a"):
            return
        self.mode = mode
        for key, btn in self.mode_buttons.items():
            btn.setChecked(key == mode)
        self.video_group.setVisible(mode == "v2a")
        self.batch_spin.setEnabled(mode == "t2a")
        self.batch_spin.setVisible(mode == "t2a")   # 视频一次出一条，数量无意义
        self.batch_label.setVisible(mode == "t2a")

        self.model_combo.blockSignals(True)
        self.model_combo.clear()
        for row in self._catalog:
            if row["kind"] == mode:
                self.model_combo.addItem(row["title"], row["id"])
        self.model_combo.blockSignals(False)

        idx = self.model_combo.findData(prefer) if prefer else -1
        if idx >= 0:
            self.model_combo.setCurrentIndex(idx)
        self._on_model_changed()

    def _on_model_changed(self):
        key = self.model_combo.currentData()
        if not key:
            return
        row = next((r for r in self._catalog if r["id"] == key), {})
        missing = row.get("missing") or []
        if missing:
            self.model_hint.setText("缺件：" + "；".join(missing))
        else:
            self.model_hint.setText("%s Hz · 固定 %.1f s · %s" % (
                row.get("sample_rate", 48000), row.get("seconds") or 0,
                "蒸馏 4 步（快）" if row.get("family") == "dflow" else "流匹配（慢，细节多）"))
        self.badge_model.setObjectName("Badge")
        self.badge_model.setText("模型" + ("不可用" if missing else "待加载"))
        self._restyle(self.badge_model)

    # ------------------------------------------------------------------
    # 参数
    # ------------------------------------------------------------------
    def _job(self):
        key = self.model_combo.currentData()
        if not key:
            raise ValueError("先选一个模型。")
        missing = catalog.check(key)
        if missing:
            raise ValueError("模型不可用：" + "；".join(missing))
        prompt = self.en_edit.toPlainText().strip()
        video = self.video_edit.text().strip()
        if self.mode == "v2a":
            if not os.path.isfile(video):
                raise ValueError("先选一个存在的视频文件。")
        elif not prompt:
            raise ValueError("英文提示词不能为空。")

        out_dir = self.out_edit.text().strip()
        if not out_dir:
            raise ValueError("先选输出目录。")
        base = self.prefix_edit.text().strip() or "sfx"
        prefix = "%s_%s" % (base, time.strftime("%Y%m%d-%H%M%S"))
        return SfxJob(
            model_id=key,
            prompt=prompt,
            batch=self.batch_spin.value() if self.mode == "t2a" else 1,
            cfg=self.cfg_spin.value(),
            seed=self.seed_spin.value(),
            out_dir=os.path.abspath(out_dir),
            prefix=prefix,
            video=video,
            start=self.start_spin.value(),
            device=self.device_combo.currentData() or "cuda",
        )

    # ------------------------------------------------------------------
    # 动作
    # ------------------------------------------------------------------
    def start(self):
        if self._running:
            return
        try:
            job = self._job()
        except ValueError as exc:
            self.append_log(str(exc))
            return
        try:
            os.makedirs(job.out_dir, exist_ok=True)
        except Exception as exc:
            self.append_log("输出目录建不出来：%s" % exc)
            return

        self._running = True
        self._t0 = time.time()
        self._set_enabled(False)
        self.progress.setValue(0)
        self.status_label.setText("准备中…")
        self._ticker.start()
        self.append_log("开始：%s，%d 条 → %s" % (
            self.model_combo.currentText(), job.batch, job.out_dir))
        self.job_requested.emit(job)

    def stop(self):
        if self._running:
            self.runner.request_cancel()
            self.status_label.setText("正在停止…")
            self.btn_stop.setEnabled(False)

    def translate(self):
        if self._running:
            return
        text = self.zh_edit.toPlainText().strip()
        if not text:
            self.append_log("先写中文描述。")
            return
        self._running = True
        self._t0 = time.time()
        self._set_enabled(False)
        self.status_label.setText("翻译中…")
        self.append_log("翻译：%s" % text[:40])
        self.job_requested.emit(SfxJob(op="translate", text=text))

    def _selected_path(self):
        model = self.table.selectionModel()
        rows = model.selectedRows() if model else []
        if not rows:
            return self._rows[-1] if self._rows else ""
        item = self.table.item(rows[0].row(), 3)
        return item.data(QtCore.Qt.UserRole) if item else ""

    def _play_selected(self):
        self._play(self._selected_path())

    def _play(self, path):
        if not path or not os.path.isfile(path):
            self.append_log("文件不存在：%s" % path)
            return
        if path.lower().endswith(VIDEO_EXT) or not HAS_AUDIO:
            try:
                os.startfile(path)          # 视频交给系统播放器
            except Exception as exc:
                self.append_log("打不开：%s" % exc)
            return
        self.player.setSource(QtCore.QUrl.fromLocalFile(path))
        self.player.play()
        self.now_label.setText("▶ " + os.path.basename(path))

    def _on_play_state(self, state):
        if state == QMediaPlayer.PlaybackState.StoppedState:
            self.now_label.setText("")

    def _reveal_selected(self):
        path = self._selected_path()
        if path and os.path.isfile(path):
            subprocess.Popen(["explorer", "/select,", os.path.normpath(path)])

    def _clear_rows(self):
        self.table.setRowCount(0)
        self._rows = []

    def _pick_video(self):
        files, _ = QtWidgets.QFileDialog.getOpenFileNames(
            self, "选择视频", "",
            "视频 (*.mp4 *.mov *.mkv *.avi *.mxf *.webm);;所有文件 (*.*)")
        if files:
            self.video_edit.setText(files[0])
            self.video_edit.setCursorPosition(0)   # 长路径先看开头的盘符

    def _pick_out(self):
        d = QtWidgets.QFileDialog.getExistingDirectory(self, "选择输出目录")
        if d:
            self.out_edit.setText(d)

    # ------------------------------------------------------------------
    # 事件
    # ------------------------------------------------------------------
    def _on_event(self, ev):
        kind = ev.get("ev")
        if kind == "stage":
            msg = ev.get("msg") or ""
            if msg:
                self.status_label.setText(msg)
                self.append_log(msg)
        elif kind == "log":
            self.append_log(ev.get("msg") or "")
        elif kind == "progress":
            total = ev.get("total") or 0
            done = ev.get("done") or 0
            if total:
                self.progress.setValue(int(done / float(total) * 1000))
        elif kind == "loaded":
            self.badge_model.setObjectName("BadgeOk")
            self.badge_model.setText("已加载 · %.1f s" % (ev.get("seconds") or 0))
            self._restyle(self.badge_model)
            self.append_log("模型就绪：%s，耗时 %.1f s%s" % (
                ev.get("key"), ev.get("seconds") or 0,
                "，显存 %.1f GB" % ev["vram"] if ev.get("vram") else ""))
        elif kind == "result":
            self._add_row(ev)
        elif kind == "translated":
            text = ev.get("text") or ""
            self.en_edit.setPlainText(text)
            self.append_log("译文（%s）：%s" % (ev.get("engine") or "?", text))
        elif kind == "hello":
            self.badge_device.setText(
                ("GPU · %s" % ev["gpu"]) if ev.get("gpu") else "仅 CPU")
        elif kind == "error":
            self.append_log("出错：%s" % (ev.get("message") or ""))

    def _add_row(self, ev):
        row = self.table.rowCount()
        self.table.insertRow(row)
        path = ev.get("path", "")
        cells = [
            QtWidgets.QTableWidgetItem(str(ev.get("index", row + 1))),
            QtWidgets.QTableWidgetItem(self.en_edit.toPlainText().strip()[:60] or "—"),
            QtWidgets.QTableWidgetItem("%.2f s" % (ev.get("seconds") or 0)),
            QtWidgets.QTableWidgetItem(os.path.basename(path)),
        ]
        cells[0].setTextAlignment(QtCore.Qt.AlignCenter)
        cells[2].setTextAlignment(QtCore.Qt.AlignRight | QtCore.Qt.AlignVCenter)
        cells[3].setData(QtCore.Qt.UserRole, path)
        cells[3].setToolTip(path)
        for col, item in enumerate(cells):
            self.table.setItem(row, col, item)
        self._rows.append(path)
        self.append_log("写出 %s（%.2f s）"
                        % (os.path.basename(path), ev.get("seconds") or 0))

    def _on_finished(self, ok, message):
        self._running = False
        self._ticker.stop()
        self._set_enabled(True)
        self.status_label.setText(message or "就绪")
        if message:
            self.append_log(message)
        if ok:
            self.progress.setValue(1000)
        self._save_settings()

    def _tick(self):
        if not self._running:
            return
        base = self.status_label.text().split(" · 已用")[0]
        self.status_label.setText("%s · 已用 %.1f s" % (base, time.time() - self._t0))

    def _set_enabled(self, on):
        for w in (self.btn_generate, self.btn_translate, self.model_combo,
                  self.zh_edit, self.en_edit, self.video_edit, self.btn_video,
                  self.start_spin, self.cfg_spin, self.seed_spin,
                  self.out_edit, self.btn_out, self.prefix_edit,
                  self.device_combo):
            w.setEnabled(on)
        self.batch_spin.setEnabled(on and self.mode == "t2a")
        for btn in self.mode_buttons.values():
            btn.setEnabled(on)
        self.btn_stop.setEnabled(not on)

    def _restyle(self, widget):
        widget.style().unpolish(widget)
        widget.style().polish(widget)

    def append_log(self, text):
        if not text:
            return
        self.log.appendPlainText("%s  %s" % (time.strftime("%H:%M:%S"), text))

    # ------------------------------------------------------------------
    def closeEvent(self, event):
        if self._running:
            self.runner.request_cancel()
        self._ticker.stop()
        if getattr(self.runner, "bridge", None) is not None:
            try:
                self.runner.bridge.close()
            except Exception:
                pass
        self.thread.quit()
        self.thread.wait(4000)
        self._save_settings()
        super().closeEvent(event)


def run(model_id=None, prompt=None, out_dir=None, mode="t2a", device="cuda"):
    app = QtWidgets.QApplication.instance()
    created = app is None
    if created:
        app = QtWidgets.QApplication(sys.argv)
    from .idw_theme import EXTRA_QSS, QSS
    if created:
        app.setStyleSheet(QSS + EXTRA_QSS)
    if os.path.isfile(ICON_PATH):
        app.setWindowIcon(QtGui.QIcon(ICON_PATH))
    win = SfxWindow(model_id=model_id, prompt=prompt, out_dir=out_dir,
                    mode=mode, device=device)
    win.show()
    return app.exec()
