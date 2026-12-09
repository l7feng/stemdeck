# -*- coding: utf-8 -*-
"""音效生成窗口自测（离屏，不抢焦点也不开真窗口）。

    set QT_QPA_PLATFORM=offscreen
    python tests/sfx_smoke.py            # 只查界面与参数联动
    python tests/sfx_smoke.py --live     # 再真跑一次 DFlow 生成（约 30 s）
"""
import os
import sys
import tempfile

SRC = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "src"))
sys.path.insert(0, SRC)
os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

from PySide6 import QtCore, QtWidgets  # noqa: E402

from stemdeck.gui.idw_theme import EXTRA_QSS, QSS  # noqa: E402
from stemdeck.gui.sfx import SfxWindow  # noqa: E402
from stemdeck.sfx import catalog  # noqa: E402

results = []


def check(name, ok, detail=""):
    results.append((name, ok, detail))
    print("%s %s %s" % ("PASS" if ok else "FAIL", name, detail), flush=True)


def ui_checks(win):
    t2a = [r["id"] for r in catalog.describe() if r["kind"] == "t2a"]
    v2a = [r["id"] for r in catalog.describe() if r["kind"] == "v2a"]

    win._apply_mode("t2a")
    got = [win.model_combo.itemData(i) for i in range(win.model_combo.count())]
    check("文本模式模型齐全", sorted(got) == sorted(t2a), str(got))
    check("文本模式不显示视频区", not win.video_group.isVisible())

    win._apply_mode("v2a")
    got = [win.model_combo.itemData(i) for i in range(win.model_combo.count())]
    check("视频模式模型齐全", sorted(got) == sorted(v2a), str(got))
    check("视频模式显示视频区", win.video_group.isVisible())

    win._apply_mode("t2a")
    win.en_edit.setPlainText("")
    win.out_edit.setText(tempfile.mkdtemp())
    try:
        win._job()
        check("空提示词被拦下", False, "没有抛错")
    except ValueError as exc:
        check("空提示词被拦下", "提示词" in str(exc), str(exc))

    win.en_edit.setPlainText("glass breaking on a tiled floor")
    job = win._job()
    check("任务参数成型", job.model_id and job.prefix.startswith("sfx"), job.model_id)
    check("输出目录已规范化", os.path.isabs(job.out_dir), job.out_dir)


def live_check(app, win, out_dir):
    win._apply_mode("t2a")
    idx = win.model_combo.findData("woosh_dflow")
    win.model_combo.setCurrentIndex(idx if idx >= 0 else 0)
    win.en_edit.setPlainText("glass breaking on a tiled floor")
    win.out_edit.setText(out_dir)
    win.batch_spin.setValue(1)
    win.prefix_edit.setText("smoke")

    state = {}

    class Finisher(QtCore.QObject):
        @QtCore.Slot(bool, str)
        def on_finished(self, ok, msg):
            state["ok"], state["msg"] = ok, msg

    fin = Finisher()
    win.runner.finished.connect(fin.on_finished)

    def poll():
        if "msg" in state:
            app.quit()

    poller = QtCore.QTimer()
    poller.timeout.connect(poll)
    poller.start(300)
    QtCore.QTimer.singleShot(500, win.start)
    QtCore.QTimer.singleShot(240000, app.quit)
    app.exec()
    poller.stop()

    check("生成成功", state.get("ok") is True, str(state.get("msg")))
    check("结果表有一行", win.table.rowCount() == 1, "rows=%d" % win.table.rowCount())
    path = win.table.item(0, 3).data(QtCore.Qt.UserRole) if win.table.rowCount() else ""
    check("文件真的写出", bool(path) and os.path.isfile(path), str(path))
    if path and os.path.isfile(path):
        check("产物时长 5 s", abs(os.path.getsize(path) / (48000 * 4) - 5.0) < 0.1,
              "%.2f MB" % (os.path.getsize(path) / 1e6))


def main():
    live = "--live" in sys.argv
    app = QtWidgets.QApplication(sys.argv)
    app.setStyleSheet(QSS + EXTRA_QSS)
    win = SfxWindow()
    win.show()

    ui_checks(win)
    if live:
        live_check(app, win, tempfile.mkdtemp())

    win.close()
    bad = [n for n, ok, _ in results if not ok]
    print("\n合计 %d 项，失败 %d 项" % (len(results), len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
