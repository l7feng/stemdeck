# -*- coding: utf-8 -*-
"""MDX23C-InstVoc HQ 两轨（人声 / 伴奏）。

网络定义取自 UVR 的 lib_v5.tfc_tdf_v3（运行时加入 sys.path）。
分块参数照 UVR 的 demix 路径：chunk = hop_length*(dim_t-1)，均匀重叠相加后除以 overlap。
"""
import os
import sys

import torch

from .base import Engine, Track

KEY_MAP = {"Vocals": "vocals", "Instrumental": "instrumental"}
LABELS = {"vocals": "人声", "instrumental": "伴奏"}


class MDX23CEngine(Engine):
    key = "mdx23c"
    title = "MDX23C-InstVoc HQ"
    page = "music"
    sample_rate = 44100
    tracks = [Track("vocals", "人声"), Track("instrumental", "伴奏")]

    def __init__(self, entry, roots):
        super().__init__(entry, roots)
        self.model = None
        self.cfg = None

    def load(self, device="cuda"):
        uvr_app = self.roots.get("uvr_app", "")
        if not os.path.isfile(os.path.join(uvr_app, "lib_v5", "tfc_tdf_v3.py")):
            raise RuntimeError("UVR lib_v5 不存在：%s" % uvr_app)
        if uvr_app not in sys.path:
            sys.path.insert(0, uvr_app)

        from omegaconf import OmegaConf  # noqa: E402
        from lib_v5.tfc_tdf_v3 import TFC_TDF_net  # noqa: E402

        cfg = OmegaConf.load(self.entry["config"])
        self.device = device if (device == "cuda" and torch.cuda.is_available()) else "cpu"
        model = TFC_TDF_net(cfg, device=self.device)
        state = torch.load(self.entry["weights"], map_location="cpu")
        model.load_state_dict(state)
        model.to(self.device).eval()
        self.model, self.cfg = model, cfg
        self.sample_rate = int(cfg.audio.sample_rate)

    def separate(self, mix, progress=None, cancel=None):
        cfg = self.cfg
        model = self.model
        opts = self.entry.get("options", {})
        overlap = int(opts.get("overlap", 2))
        batch_size = int(opts.get("batch_size", 2))

        segment = int(cfg.inference.dim_t)
        chunk = int(cfg.audio.hop_length) * (segment - 1)
        hop = chunk // overlap

        n = mix.shape[1]
        pad_size = hop - (n - chunk) % hop
        padded = torch.cat([
            torch.zeros(2, chunk - hop, dtype=mix.dtype),
            mix,
            torch.zeros(2, pad_size + chunk - hop, dtype=mix.dtype),
        ], dim=1)

        chunks = padded.unfold(1, chunk, hop).transpose(0, 1)   # (n_chunks, 2, chunk)
        total = chunks.shape[0]
        n_batches = (total + batch_size - 1) // batch_size

        try:
            n_stems = int(model.num_target_instruments)
        except Exception:
            n_stems = int(model.module.num_target_instruments)

        X = torch.zeros(n_stems, 2, padded.shape[1], dtype=torch.float32, device=self.device)
        cnt = 0
        with torch.inference_mode():
            for i in range(n_batches):
                s0 = i * batch_size
                s1 = min(s0 + batch_size, total)
                batch = chunks[s0:s1].to(self.device)
                out = model(batch)
                for w in out:
                    start = cnt * hop
                    X[..., start:start + chunk] += w
                    cnt += 1
                del batch, out
                self.checkpoint(cancel, progress, cnt, total)

        est = X[..., chunk - hop:-(pad_size + chunk - hop)] / overlap
        instruments = list(cfg.training.instruments)
        stems = {}
        for idx, name in enumerate(instruments):
            key = KEY_MAP.get(name, str(name).lower())
            stems[key] = est[idx].detach().cpu()
        return stems
