# -*- coding: utf-8 -*-
"""cuFFT 兜底补丁。

本机（RTX 4060 Ti + 驱动 572.83 + torch 2.0.1+cu118）上，torch.fft.rfft / torch.stft
只要在 CUDA 上调用就是 0xC0000005 硬崩，进程直接死，Python 层抓不到。
做法：stft/istft 的张量参数全部搬到 CPU 算，结果再搬回原设备；网络主体仍在 GPU。
幂等：已打过补丁（torch._fft_cpu_patched）就直接返回。
"""
import torch

_MARK = "_fft_cpu_patched"


def install(verbose=False):
    """返回 True 表示本次安装，False 表示此前已安装。"""
    if getattr(torch, _MARK, False):
        return False

    orig_stft, orig_istft = torch.stft, torch.istft

    def _to_cpu(v):
        return v.cpu() if torch.is_tensor(v) else v

    def stft(input, *args, **kwargs):
        if torch.is_tensor(input) and input.is_cuda:
            out = orig_stft(_to_cpu(input), *[_to_cpu(a) for a in args],
                            **{k: _to_cpu(v) for k, v in kwargs.items()})
            return out.to(input.device)
        return orig_stft(input, *args, **kwargs)

    def istft(input, *args, **kwargs):
        if torch.is_tensor(input) and input.is_cuda:
            out = orig_istft(_to_cpu(input), *[_to_cpu(a) for a in args],
                             **{k: _to_cpu(v) for k, v in kwargs.items()})
            return out.to(input.device)
        return orig_istft(input, *args, **kwargs)

    torch.stft, torch.istft = stft, istft
    setattr(torch, _MARK, True)
    if verbose:
        print("[fftfix] 已安装：STFT/iSTFT 的 FFT 计算走 CPU，网络主体仍在原设备")
    return True


def status():
    return bool(getattr(torch, _MARK, False))
