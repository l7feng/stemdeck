# -*- coding: utf-8 -*-
"""Woosh 推理常驻子进程 —— 这个文件跑在 Woosh 自己的 Python 3.12 环境里。

跨进程的原因：StemDeck 的 venv 是 py3.9 + torch 2.0.1+cu118，Woosh 要
py3.12 + torch 2.8+cu128，两套环境不可能塞进一个解释器。

协议：stdin 收 JSON 行，stdout 回 JSON 行。stdout 必须是纯 JSON，
所以这里把 fd 1 复制一份当信道，再把 1 重定向到 stderr——上游库的
print / tqdm 就污染不到信道了。
"""
import json
import os
import sys
import time
import traceback


def _open_channel():
    """把真正的 stdout 藏起来当 JSON 信道，输出流改到 stderr。"""
    fd = os.dup(1)
    try:
        os.dup2(2, 1)
    except Exception:
        pass
    chan = os.fdopen(fd, "w", encoding="utf-8", buffering=1)
    sys.stdout = sys.stderr
    return chan


CH = _open_channel()

# 被绝对路径拉起时，解释器只会把脚本目录塞进 sys.path；woosh 包在 cwd 里
if os.path.isdir(os.path.join(os.getcwd(), "woosh")) and os.getcwd() not in sys.path:
    sys.path.insert(0, os.getcwd())

SAMPLE_RATE = 48000
LATENT_CHANNELS = 128
FRAMES = {"t2a": 501, "v2a": 801}
SECONDS = {"t2a": 5.0, "v2a": 8.0}
DFLOW_RENOISE = [0, 0.5, 0.5, 0.3]

STATE = {"key": None, "ldm": None, "synch": None, "kind": None, "family": None}
DEVICE = "cpu"


def emit(**kw):
    try:
        CH.write(json.dumps(kw, ensure_ascii=False) + "\n")
    except Exception:
        pass


def stage(name, msg, **kw):
    emit(ev="stage", stage=name, msg=msg, **kw)


def vram():
    try:
        import torch
        if torch.cuda.is_available():
            return round(torch.cuda.max_memory_allocated() / 1024 ** 3, 2)
    except Exception:
        pass
    return None


# ---------------------------------------------------------------- 模型
def use_device(spec):
    """按请求切设备；CUDA 不可用时老实退回 CPU，并回报界面。"""
    global DEVICE
    import torch

    want = (spec.get("device") or "cuda").lower()
    if want == "cuda" and not torch.cuda.is_available():
        want = "cpu"
    if want != DEVICE:
        emit(ev="log", msg="设备切到 %s" % want)
        DEVICE = want
    return DEVICE


def ensure_model(spec):
    """按 spec 加载模型；同一个 key（含设备）直接复用。"""
    import torch

    use_device(spec)
    key = "%s|%s" % (spec["key"], DEVICE)
    if STATE["key"] == key and STATE["ldm"] is not None:
        return STATE

    # 换模型先清干净：单卡没有并行余量
    STATE["ldm"] = None
    STATE["synch"] = None
    STATE["key"] = None
    if torch.cuda.is_available():
        torch.cuda.empty_cache()
        torch.cuda.reset_peak_memory_stats()

    kind = spec.get("kind", "t2a")
    family = spec.get("family", "flow")
    ckpt = spec["checkpoint"]
    t0 = time.time()
    stage("load", "加载 %s（%s，%s）…" % (spec["key"], ckpt, DEVICE))

    from woosh.components.base import LoadConfig
    from woosh.model.flowmap_from_pretrained import FlowMapFromPretrained

    if family == "dflow":
        ldm = FlowMapFromPretrained(LoadConfig(path=ckpt))
    elif kind == "v2a":
        from woosh.model.video_kontext import VideoKontext
        ldm = VideoKontext(LoadConfig(path=ckpt))
    else:
        from woosh.model.ldm import LatentDiffusionModel
        ldm = LatentDiffusionModel(LoadConfig(path=ckpt))

    ldm = ldm.eval().to(DEVICE)

    synch = None
    if kind == "v2a":
        from woosh.utils.video import SynchformerProcessor
        synch = SynchformerProcessor(frame_rate=24).eval().to(DEVICE)

    STATE.update({"key": key, "ldm": ldm, "synch": synch,
                  "kind": kind, "family": family})
    emit(ev="loaded", key=spec["key"], device=DEVICE,
         seconds=round(time.time() - t0, 2), vram=vram())
    return STATE


# ---------------------------------------------------------------- 采样
def _integrate(ldm, noise, cond, cfg):
    """官方 flowmatching_integrate 的薄包装（dopri5 自适应步长）。"""
    import torch
    from woosh.inference.flowmatching_sampler import flowmatching_integrate

    x, steps = flowmatching_integrate(
        ldm, noise=noise, cond=cond, cfg=cfg, atol=1e-3, rtol=1e-3,
        return_steps=True, device=DEVICE, dtype=torch.float64)
    emit(ev="log", msg="积分完成，%d 步" % steps)
    return x


def _sample_fast(ldm, noise, cond, cfg):
    """蒸馏模型 4 步欧拉。"""
    from woosh.inference.flowmap_sampler import sample_euler

    return sample_euler(model=ldm, noise=noise, cond=cond, num_steps=4,
                        renoise=DFLOW_RENOISE, cfg=cfg)


def _save_wavs(audio, out_dir, prefix):
    """逐条归一化后写 32-bit float WAV，返回写出的路径列表。"""
    import torch
    import torchaudio

    os.makedirs(out_dir, exist_ok=True)
    paths = []
    for i in range(audio.shape[0]):
        item = audio[i:i + 1]
        if item.dim() == 3:             # 解码器给的是 (B, 1, T)
            item = item.reshape(item.shape[0], -1)
        peak = float(item.abs().max())
        scale = peak if peak > 1.0 else 1.0
        scaled = item / scale
        path = os.path.join(out_dir, "%s_%02d.wav" % (prefix, i + 1))
        torchaudio.save(path, scaled.cpu(), SAMPLE_RATE,
                        encoding="PCM_F", bits_per_sample=32)
        paths.append((path, scaled, peak))
        emit(ev="result", kind="wav", path=path, index=i + 1,
             seconds=round(scaled.shape[-1] / float(SAMPLE_RATE), 3),
             peak=round(peak, 4), sample_rate=SAMPLE_RATE)
    return paths


def _seed_of(value):
    if value is None or int(value) < 0:
        return int.from_bytes(os.urandom(4), "big") % (2 ** 31)
    return int(value)


# ---------------------------------------------------------------- 任务
def run_t2a(args):
    import torch

    spec = args["spec"]
    st = ensure_model(spec)
    ldm = st["ldm"]
    prompt = (args.get("prompt") or "").strip()
    if not prompt:
        raise ValueError("提示词为空。")
    batch = max(1, min(8, int(args.get("batch", 1))))
    cfg = float(args.get("cfg", 4.5))
    seed = _seed_of(args.get("seed"))

    t0 = time.perf_counter()
    with torch.inference_mode():
        stage("text", "编码提示词")
        cond = ldm.get_cond({"audio": None, "description": [prompt] * batch},
                            no_dropout=True, device=DEVICE)
        torch.manual_seed(seed)
        noise = torch.randn(batch, LATENT_CHANNELS, FRAMES["t2a"], device=DEVICE)

        stage("denoise", "生成中（%d 条）" % batch)
        emit(ev="progress", done=0, total=batch, stage="denoise")
        x = (_sample_fast if st["family"] == "dflow"
             else _integrate)(ldm, noise, cond, cfg)

        stage("decode", "解码音频")
        audio = ldm.autoencoder.inverse(x).float().cpu()

    paths = _save_wavs(audio, args["out_dir"], args["prefix"])
    elapsed = time.perf_counter() - t0
    emit(ev="done", seconds=round(elapsed, 2), count=len(paths), seed=seed,
         vram=vram())


def run_v2a(args):
    import torch
    from woosh.utils.videoio import extract_video_frames, remux_video

    spec = args["spec"]
    st = ensure_model(spec)
    ldm, synch = st["ldm"], st["synch"]
    video = args.get("video") or ""
    if not os.path.isfile(video):
        raise ValueError("视频文件不存在：%s" % video)
    prompt = (args.get("prompt") or "").strip()
    start = max(0.0, float(args.get("start", 0.0)))
    cfg = float(args.get("cfg", 4.5))
    seed = _seed_of(args.get("seed"))
    span = SECONDS["v2a"]

    t0 = time.perf_counter()
    with torch.inference_mode():
        stage("video", "解码视频 %.1f–%.1f s" % (start, start + span))
        frames, rate, _pts = extract_video_frames(
            video, start_time=start, end_time=start + span)
        if frames is None or frames.shape[0] == 0:
            raise ValueError("这一段没有解出画面，换个起始时间试试。")

        stage("features", "提取画面特征")
        features = synch(frames.to(DEVICE), rate)
        cond = ldm.get_cond(
            {"audio": None, "description": [prompt or "ambient sound"],
             "synch_out": features["synch_out"]},
            no_dropout=True, device=DEVICE)

        stage("denoise", "生成中")
        emit(ev="progress", done=0, total=1, stage="denoise")
        torch.manual_seed(seed)
        noise = torch.randn(1, LATENT_CHANNELS, FRAMES["v2a"], device=DEVICE)
        x = (_sample_fast if st["family"] == "dflow"
             else _integrate)(ldm, noise, cond, cfg)

        stage("decode", "解码音频")
        audio = ldm.autoencoder.inverse(x).float().cpu()

    written = _save_wavs(audio, args["out_dir"], args["prefix"])
    for i, (path, scaled, _peak) in enumerate(written):
        stage("mux", "合成视频 %d/%d" % (i + 1, len(written)))
        mp4 = os.path.splitext(path)[0] + ".mp4"
        remux_video(output_path=mp4, video_path=video, audio_input=scaled,
                    sample_rate=SAMPLE_RATE, audio_start=start,
                    duration_seconds=span)
        emit(ev="result", kind="mp4", path=mp4, index=i + 1,
             seconds=round(span, 3), peak=None, sample_rate=SAMPLE_RATE)

    emit(ev="done", seconds=round(time.perf_counter() - t0, 2),
         count=len(written), seed=seed, vram=vram())


def run_translate(args):
    text = (args.get("text") or "").strip()
    if not text:
        raise ValueError("没有要翻译的内容。")
    import translators as ts

    errors = []
    for engine in ("bing", "iciba", "baidu"):
        try:
            out = ts.translate_text(text, from_language="zh", to_language="en",
                                    translator=engine, timeout=8)
            if out:
                emit(ev="translated", text=out, engine=engine)
                return
        except Exception as exc:      # 换下一个引擎
            errors.append("%s: %s" % (engine, exc))
    raise RuntimeError("翻译失败（需要联网）：" + "；".join(errors))


# ---------------------------------------------------------------- 主循环
def handle(req):
    op = req.get("op")
    if op == "ping":
        emit(ev="pong", pid=os.getpid(), device=DEVICE)
    elif op == "load":
        ensure_model(req["spec"])
    elif op == "gen":
        if req["spec"].get("kind") == "v2a":
            run_v2a(req)
        else:
            run_t2a(req)
    elif op == "translate":
        run_translate(req)
    elif op == "quit":
        return False
    else:
        raise ValueError("未知指令：%s" % op)
    return True


def main():
    global DEVICE
    import torch

    if torch.cuda.is_available():
        DEVICE = "cuda"
    emit(ev="hello", pid=os.getpid(), device=DEVICE,
         torch=torch.__version__,
         gpu=torch.cuda.get_device_name(0) if torch.cuda.is_available() else None)

    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except Exception as exc:
            emit(ev="error", message="指令不是合法 JSON：%s" % exc, traceback="")
            continue
        try:
            if not handle(req):
                break
        except Exception as exc:
            emit(ev="error", message="%s: %s" % (type(exc).__name__, exc),
                 traceback=traceback.format_exc())
    return 0


if __name__ == "__main__":
    sys.exit(main())
