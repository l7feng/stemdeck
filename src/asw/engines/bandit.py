# -*- coding: utf-8 -*-
"""Bandit v2 三轨（对白 / 音乐 / 音效）。

网络定义来自官方 bandit-v2 源码（运行时加入 sys.path），权重为 Lightning checkpoint。
STFT/iSTFT 钉在 CPU：本机 cuFFT 在 CUDA 上会崩，且 stitch 需要长窗，CPU 更稳。
"""
import math
import os
import sys

import torch
import torch.nn.functional as F

from .base import Engine, Track

FS = 48000

MODEL_KWARGS = dict(
    in_channels=1,
    band_type="musical",
    n_bands=64,
    normalize_channel_independently=False,
    treat_channel_as_feature=True,
    n_sqm_modules=8,
    emb_dim=128,
    rnn_dim=256,
    bidirectional=True,
    rnn_type="GRU",
    mlp_dim=512,
    hidden_activation="Tanh",
    hidden_activation_kwargs=None,
    complex_mask=True,
    use_freq_weights=True,
    n_fft=2048,
    win_length=2048,
    hop_length=512,
    window_fn="hann_window",
    wkwargs=None,
    power=None,
    center=True,
    normalized=True,
    pad_mode="reflect",
    onesided=True,
)

STEM_LABELS = {"speech": "对白", "music": "音乐", "sfx": "音效"}


def _neutralize_torch_compile():
    """torch 2.0.x 在 Windows 不支持 torch.compile，源码里 disable=True 也会检查平台。"""
    try:
        torch.compile(lambda x: x, disable=True)
    except Exception:
        torch.compile = lambda model=None, **kwargs: model


def _import_bandit(code_path):
    _neutralize_torch_compile()
    if code_path not in sys.path:
        sys.path.insert(0, code_path)
    from src.models.bandit.bandit import Bandit  # noqa: E402
    return Bandit


class BanditEngine(Engine):
    key = "bandit"
    title = "Bandit v2 multi"
    page = "film"
    sample_rate = FS
    tracks = [Track("speech", "对白"), Track("music", "音乐"), Track("sfx", "音效")]

    def __init__(self, entry, roots):
        super().__init__(entry, roots)
        self.model = None

    def load(self, device="cuda"):
        code_path = self.roots.get("bandit_code", "")
        if not os.path.isdir(code_path):
            raise RuntimeError("Bandit 源码路径无效：%s" % code_path)
        Bandit = _import_bandit(code_path)
        model = Bandit(fs=FS, stems=[t.key for t in self.tracks], **MODEL_KWARGS)

        state = torch.load(self.entry["weights"], map_location="cpu")
        sd = state.get("state_dict", state)
        cleaned = {}
        for k, v in sd.items():
            if k.startswith("model."):
                cleaned[k[len("model."):]] = v
            elif k.startswith(("loss_fn.", "metrics.", "optimizer", "lr_scheduler",
                               "inference_handler.")):
                continue
            else:
                cleaned[k] = v
        missing, _ = model.load_state_dict(cleaned, strict=False)
        missing = [m for m in missing if not m.endswith("scaled_window")]
        if len(missing) > 20:
            raise RuntimeError("权重与模型结构不匹配（缺 %d 项），检查 checkpoint 与 bandit-mus64.yaml 是否同源" % len(missing))

        model.eval()
        self.device = device if (device == "cuda" and torch.cuda.is_available()) else "cpu"
        model.to(self.device)
        # 关键：FFT 模块固定 CPU（cuFFT 会崩，且这里必须与 stft 补丁配合）
        model.stft.to("cpu")
        model.istft.to("cpu")
        self.model = model

    # -- 推理 -----------------------------------------------------------
    def _separate_chunk_batch(self, batch_cpu):
        model = self.model
        dev = next(model.band_split.parameters()).device
        length = batch_cpu.shape[-1]
        X = model.stft(batch_cpu)
        Xg = X.to(dev)
        z = model.band_split(Xg)
        if dev.type == "cuda":
            with torch.autocast("cuda", dtype=torch.bfloat16):
                q = model.tf_model(z)
            q = q.float()
        else:
            q = model.tf_model(z)
        out = {}
        for stem, mem in model.mask_estim.items():
            m = mem(q)
            s = model.mask(Xg, m.to(Xg.dtype))
            s = torch.reshape(s, Xg.shape)
            out[stem] = model.istft(s.cpu(), length)
        return out

    def separate(self, mix, progress=None, cancel=None):
        opts = self.entry.get("options", {})
        chunk = int(float(opts.get("chunk_seconds", 8.0)) * FS)
        hop = int(float(opts.get("hop_seconds", 1.0)) * FS)
        batch_size = int(opts.get("batch_size", 4))
        overlap = chunk - hop
        scaler = chunk / (2 * hop)
        window = (torch.hann_window(chunk)[None, None, :] / scaler)

        x = mix[None, :, :]
        n = x.shape[-1]
        front_pad = 2 * overlap
        n_chunks = int(math.ceil((n + 2 * front_pad - chunk) / hop)) + 1
        end_pad = (n_chunks - 1) * hop + chunk - n
        padded = n + 2 * front_pad + end_pad

        if front_pad >= n:
            x = F.pad(x, (n - 1, n - 1), mode="reflect")
            remaining = front_pad - (n - 1)
            x = F.pad(x, (remaining, remaining + end_pad), mode="constant")
        elif front_pad + end_pad >= n:
            x = F.pad(x, (front_pad, n - 1), mode="reflect")
            remaining = front_pad + end_pad - (n - 1)
            x = F.pad(x, (0, remaining), mode="constant")
        else:
            x = F.pad(x, (front_pad, front_pad + end_pad), mode="reflect")

        c = x.shape[1]
        unfolded = F.unfold(x.reshape(c, 1, -1, 1), kernel_size=(chunk, 1), stride=(hop, 1))
        chunks = unfolded.permute(0, 2, 1)          # (C, n_chunks, chunk)
        total = chunks.shape[1]
        n_batches = int(math.ceil(total / batch_size))
        buf = {t.key: [] for t in self.tracks}

        with torch.inference_mode():
            for i in range(n_batches):
                s0 = i * batch_size
                s1 = min((i + 1) * batch_size, total)
                batch = chunks[:, s0:s1, :].reshape(-1, 1, chunk)
                out = self._separate_chunk_batch(batch)
                for k in buf:
                    buf[k].append(out[k].reshape(c, -1, chunk))
                del batch, out
                self.checkpoint(cancel, progress, s1, total)

        stems = {}
        for k, parts in buf.items():
            cat = torch.cat(parts, dim=1)
            cat = cat * window
            cat = cat.permute(0, 2, 1)
            folded = F.fold(cat, output_size=(padded, 1), kernel_size=(chunk, 1), stride=(hop, 1))
            stems[k] = folded[None, :, 0, front_pad:front_pad + n, 0].squeeze(0).cpu()
        return stems
