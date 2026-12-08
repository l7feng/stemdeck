# -*- coding: utf-8 -*-
"""后台工作线程：加载引擎、逐文件分离、写盘。

界面层只发信号，不直接碰模型；推理全部在这里跑，界面不会卡。
"""
import os
import time
import traceback
from dataclasses import dataclass, field
from typing import List, Optional

import torch
from PySide6 import QtCore

from .. import audio, engines, registry
from ..engines.base import Cancelled


@dataclass
class Job:
    model_id: str
    device: str
    files: List[str]
    out_dir: str
    tracks: Optional[List[str]] = None
    overwrite: bool = False
    row_of: dict = field(default_factory=dict)   # 路径 → 表格行号


class SeparationWorker(QtCore.QObject):
    log = QtCore.Signal(str)
    file_state = QtCore.Signal(int, str)          # 行号, 状态文本
    progress = QtCore.Signal(int, int, int)       # 行号, 已完成块, 总块
    finished = QtCore.Signal(bool, str)

    def __init__(self):
        super().__init__()
        self._cancel = False
        self._engine = None
        self._engine_key = None

    # -- 对外接口（在主线程调用）---------------------------------------
    def request_cancel(self):
        self._cancel = True

    def release_engine(self):
        if self._engine is not None:
            self._engine = None
            self._engine_key = None
            if torch.cuda.is_available():
                torch.cuda.empty_cache()

    # -- 线程内执行 ---------------------------------------------------
    @QtCore.Slot(object)
    def run_job(self, job: Job):
        self._cancel = False
        t_all = time.time()
        try:
            engine = self._ensure_engine(job.model_id, job.device)
            n_files = len(job.files)
            for idx, path in enumerate(job.files):
                if self._cancel:
                    raise Cancelled()
                row = job.row_of.get(path, idx)
                self.file_state.emit(row, "处理中")
                self.log.emit("[%d/%d] %s" % (idx + 1, n_files, os.path.basename(path)))

                t0 = time.time()
                wav, sr = audio.load_audio(path, engine.sample_rate)
                duration = wav.shape[1] / float(engine.sample_rate)
                self.log.emit("  时长 %.1f s，原采样率 %d → 引擎 %d Hz"
                              % (duration, sr, engine.sample_rate))

                stems = engine.separate(
                    wav,
                    progress=lambda done, total, r=row: self.progress.emit(r, done, total),
                    cancel=lambda: self._cancel,
                )
                stems = engine.filter_tracks(stems, job.tracks)
                if not stems:
                    raise RuntimeError("所选轨道与该引擎输出不匹配：%s" % job.tracks)

                base = os.path.splitext(os.path.basename(path))[0]
                written = []
                for key, tensor in stems.items():
                    p = audio.save_wav(os.path.join(job.out_dir, "%s_%s.wav" % (base, key)),
                                       tensor, engine.sample_rate, overwrite=job.overwrite)
                    written.append(os.path.basename(p))
                spent = time.time() - t0
                self.file_state.emit(row, "完成 · %d 轨 · %.1f s" % (len(written), spent))
                self.log.emit("  写出 %s（%.1f s，%.2fx）"
                              % ("、".join(written), spent, duration / spent if spent else 0))

            self.finished.emit(True, "全部完成：%d 个文件，用时 %.1f s"
                               % (n_files, time.time() - t_all))
        except Cancelled:
            self.log.emit("已取消；已写出的文件保留，未开始的文件未处理。")
            self.finished.emit(False, "已取消")
        except Exception as exc:  # 界面要看到原因，不能静默
            self.log.emit("出错：%s" % exc)
            self.log.emit(traceback.format_exc().strip())
            self.finished.emit(False, "出错：%s" % exc)

    def _ensure_engine(self, model_id, device):
        key = (model_id, device)
        if self._engine is not None and self._engine_key == key:
            return self._engine
        self.release_engine()

        missing = registry.check(model_id)
        if missing:
            raise RuntimeError("模型不可用：" + "；".join(missing))

        entry = registry.models().get(model_id, {})
        self.log.emit("加载 %s（%s）…" % (entry.get("title", model_id), device))
        t0 = time.time()
        engine = engines.build(model_id)
        engine.load(device=device)
        self.log.emit("  就绪：device=%s，%.1f s" % (engine.device, time.time() - t0))
        self._engine, self._engine_key = engine, key
        return engine
