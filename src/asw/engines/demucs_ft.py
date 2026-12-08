# -*- coding: utf-8 -*-
"""Demucs v4 htdemucs_ft 四轨（鼓 / 贝斯 / 其他 / 人声）。

用 demucs 4.0.1 自带的 apply_model：split=True 自带分段与重叠，长文件不需要外部再切。
"""
from pathlib import Path
import sys

import torch

from .base import Engine, Track

LABELS = {"drums": "鼓", "bass": "贝斯", "other": "其他", "vocals": "人声"}


class DemucsEngine(Engine):
    key = "demucs"
    title = "Demucs v4 htdemucs_ft"
    page = "music"
    sample_rate = 44100
    tracks = [Track("drums", "鼓"), Track("bass", "贝斯"),
              Track("other", "其他"), Track("vocals", "人声")]

    def __init__(self, entry, roots):
        super().__init__(entry, roots)
        self.model = None

    def load(self, device="cuda"):
        # demucs 不在 site-packages 里，UVR 把它以源码形式放在 app/demucs，运行时靠 sys.path
        uvr_app = self.roots.get("uvr_app", "")
        if uvr_app and uvr_app not in sys.path:
            sys.path.insert(0, uvr_app)
        from demucs.pretrained import get_model  # 延迟导入，避免没装时影响其他引擎

        repo = Path(self.entry["repo"])
        if not repo.is_dir():
            raise RuntimeError("Demucs 模型目录不存在：%s" % repo)
        model = get_model(name=self.entry.get("model_name", "htdemucs_ft"), repo=repo)
        self.device = device if (device == "cuda" and torch.cuda.is_available()) else "cpu"
        model.to(self.device).eval()
        self.model = model
        self.sample_rate = int(model.samplerate)
        self.tracks = [Track(s, LABELS.get(s, s)) for s in model.sources]

    def separate(self, mix, progress=None, cancel=None):
        from demucs.apply import apply_model

        opts = self.entry.get("options", {})
        kwargs = dict(
            device=self.device,
            shifts=int(opts.get("shifts", 1)),
            split=bool(opts.get("split", True)),
            overlap=float(opts.get("overlap", 0.25)),
            progress=False,
        )
        # apply_model 内部按 split 分段，这里用 sample callback 无法逐块回报；
        # 取消只在开始前与结束后生效（长文件取消靠上层终止进程）。
        self.checkpoint(cancel, progress, 0, 1)
        with torch.inference_mode():
            out = apply_model(self.model, mix[None], **kwargs)[0]
        self.checkpoint(cancel, progress, 1, 1)
        return {s: out[i].detach().cpu() for i, s in enumerate(self.model.sources)}
