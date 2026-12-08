# -*- coding: utf-8 -*-
"""界面功能自测：页面切换、引擎联动、轨道勾选、运行中取消（离屏运行，不抢焦点）。

    set QT_QPA_PLATFORM=offscreen
    python tests/gui_smoke.py

注意：信号接到「普通函数」时，PySide6 会让槽在发出信号的线程里执行。
worker 的信号必须显式用 QueuedConnection（或接到 QObject 的方法），
否则 app.quit() 会跨线程调用，主循环收不到，脚本看起来像挂死。
"""
import os
import sys

SRC = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "src"))
sys.path.insert(0, SRC)
os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

from PySide6 import QtCore, QtWidgets  # noqa: E402

from stemdeck import fftfix  # noqa: E402
from stemdeck.gui.app import MainWindow  # noqa: E402
from stemdeck.gui.idw_theme import EXTRA_QSS, QSS  # noqa: E402

FIX = r"D:\My-Temporary\_scratch\stemdeck-test"
FILM = os.path.join(FIX, "film_voice_40s.wav")
OUT = os.path.join(FIX, "gui-cancel")

results = []


def check(name, ok, detail=""):
    results.append((name, ok, detail))
    print("%s %s %s" % ("PASS" if ok else "FAIL", name, detail), flush=True)


def main():
    fftfix.install()
    app = QtWidgets.QApplication(sys.argv)
    app.setStyleSheet(QSS + EXTRA_QSS)

    # --- 1. 页面切换与引擎联动 ---
    win = MainWindow(files=[FILM], out_dir=OUT, page="film")
    win.show()
    check("影视页引擎=Bandit", win.current_model == "bandit_multi", win.current_model)
    check("影视页三轨", sorted(win.track_checks) == ["music", "sfx", "speech"],
          str(sorted(win.track_checks)))

    win._apply_page("music")
    check("音乐页默认引擎=MDX23C", win.current_model == "mdx23c_instvoc_hq",
          win.current_model)
    check("音乐页两轨", sorted(win.track_checks) == ["instrumental", "vocals"],
          str(sorted(win.track_checks)))
    check("音乐页采样率 44100", "44100" in win.sr_label.text(), win.sr_label.text())

    idx = win.engine_combo.findData("htdemucs_ft")
    check("音乐页能选到 Demucs", idx >= 0, "index=%d" % idx)
    if idx >= 0:
        win.engine_combo.setCurrentIndex(idx)
        check("Demucs 四轨", sorted(win.track_checks) == ["bass", "drums", "other", "vocals"],
              str(sorted(win.track_checks)))
        check("Demucs 采样率 44100", "44100" in win.sr_label.text(), win.sr_label.text())

    win._apply_page("film")
    check("切回影视页仍是 Bandit", win.current_model == "bandit_multi", win.current_model)

    # --- 2. 勾选与未勾选 ---
    win.track_checks["sfx"].setChecked(False)
    tracks = [k for k, c in win.track_checks.items() if c.isChecked()]
    check("取消勾选后只剩两轨", sorted(tracks) == ["music", "speech"], str(tracks))
    win.track_checks["sfx"].setChecked(True)

    # --- 3. 运行中取消 ---
    if os.path.isdir(OUT):
        for f in os.listdir(OUT):
            os.remove(os.path.join(OUT, f))
    state = {}

    class Finisher(QtCore.QObject):
        """必须是 QObject 的方法：普通函数槽会在 worker 线程里执行。"""

        @QtCore.Slot(bool, str)
        def on_finished(self, ok, msg):
            state["ok"], state["msg"] = ok, msg

    fin = Finisher()
    win.worker.finished.connect(fin.on_finished)

    def poll():
        if "msg" in state:
            app.quit()

    poller = QtCore.QTimer()
    poller.timeout.connect(poll)
    poller.start(300)

    QtCore.QTimer.singleShot(800, win.start)
    QtCore.QTimer.singleShot(20000, win.stop)      # 加载约 6 s 后，处理中途取消
    QtCore.QTimer.singleShot(90000, app.quit)      # 兜底
    app.exec()
    poller.stop()

    check("取消后收到结束信号", "msg" in state, str(state))
    check("取消状态为已取消", state.get("ok") is False and "取消" in state.get("msg", ""),
          state.get("msg", ""))
    left = os.listdir(OUT) if os.path.isdir(OUT) else []
    check("取消后不留半成品", left == [], str(left))
    check("取消后控件恢复可用", win.btn_start.isEnabled() and not win.btn_stop.isEnabled())

    bad = [n for n, ok, _ in results if not ok]
    print("\n合计 %d 项，失败 %d 项" % (len(results), len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
