# -*- coding: utf-8 -*-
"""音频读写：解码到 (2, N) float32，写 WAV。"""
import os
import shutil
import subprocess
import tempfile

import torch
import torchaudio as ta

TARGET_CHANNELS = 2


class AudioError(RuntimeError):
    pass


def load_audio(path, sample_rate=None):
    """解码为 (2, N) float32；采样率不匹配时重采样。"""
    if not os.path.isfile(path):
        raise AudioError("输入不存在：%s" % path)
    try:
        wav, sr = ta.load(path)
    except Exception:
        wav, sr = _load_via_ffmpeg(path)

    if wav.dim() == 1:
        wav = wav[None, :]
    if wav.shape[0] == 1:
        wav = wav.repeat(2, 1)
    elif wav.shape[0] > 2:
        wav = wav[:2]

    if sample_rate and sr != sample_rate:
        wav = ta.functional.resample(wav, sr, sample_rate)
        sr = sample_rate
    return wav.contiguous(), sr


def _load_via_ffmpeg(path):
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        raise AudioError("torchaudio 解码失败且系统无 ffmpeg：%s" % path)
    tmp = os.path.join(tempfile.gettempdir(), "stemdeck_decode_%d.wav" % os.getpid())
    cmd = [ffmpeg, "-y", "-v", "error", "-i", path, "-ac", str(TARGET_CHANNELS), tmp]
    subprocess.run(cmd, check=True, creationflags=0x08000000 if os.name == "nt" else 0)
    try:
        return ta.load(tmp)
    finally:
        if os.path.exists(tmp):
            os.remove(tmp)


def save_wav(path, tensor, sample_rate, overwrite=False):
    """写出 32-bit float WAV；不覆盖时自动加 _1、_2 后缀。返回实际路径。"""
    if tensor.dim() == 3:
        tensor = tensor.squeeze(0)
    out = path
    if os.path.exists(out) and not overwrite:
        base, ext = os.path.splitext(path)
        i = 1
        while os.path.exists("%s_%d%s" % (base, i, ext)):
            i += 1
        out = "%s_%d%s" % (base, i, ext)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    ta.save(out, tensor.cpu(), sample_rate, encoding="PCM_F", bits_per_sample=32)
    return out
