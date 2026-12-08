# -*- coding: utf-8 -*-
"""引擎统一接口。界面层只认这里，不直接碰模型。"""
import abc
from dataclasses import dataclass
from typing import Callable, Dict, List, Optional

import torch

Progress = Optional[Callable[[int, int], None]]
Cancel = Optional[Callable[[], bool]]


class Cancelled(Exception):
    """用户取消。"""


@dataclass(frozen=True)
class Track:
    key: str
    label: str


class Engine(abc.ABC):
    key = ""            # bandit / mdx23c / demucs
    title = ""
    page = ""           # film / music
    sample_rate = 44100
    tracks: List[Track] = []

    def __init__(self, entry, roots):
        self.entry = entry
        self.roots = roots
        self.device = "cpu"

    # -- 生命周期 -------------------------------------------------------
    @abc.abstractmethod
    def load(self, device="cuda"):
        """加载权重并放到 device。"""

    @abc.abstractmethod
    def separate(self, mix: torch.Tensor, progress: Progress = None,
                 cancel: Cancel = None) -> Dict[str, torch.Tensor]:
        """mix: (2, N) float32，已按本引擎采样率重采样。返回 {轨道key: (2,N)}。"""

    # -- 辅助 -----------------------------------------------------------
    def checkpoint(self, cancel, progress, done, total):
        if cancel and cancel():
            raise Cancelled()
        if progress:
            progress(done, total)

    def filter_tracks(self, stems, wanted=None):
        if not wanted:
            return stems
        keep = [k for k in wanted if k in stems]
        return {k: stems[k] for k in keep}

    def __repr__(self):
        return "<%s %s %sHz>" % (self.key, self.title, self.sample_rate)
