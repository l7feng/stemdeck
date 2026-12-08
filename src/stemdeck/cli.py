# -*- coding: utf-8 -*-
"""命令行入口：先跑通后端，界面后接同一套接口。

    python -m stemdeck.cli list
    python -m stemdeck.cli separate 输入.wav --engine bandit --out 输出目录
"""
import argparse
import os
import sys
import time

# 早于任何模型导入安装补丁
from . import fftfix

fftfix.install()

import torch  # noqa: E402


def _fmt_tracks(tracks):
    return " / ".join("%s（%s）" % (k, v) for k, v in tracks)


def cmd_list(args):
    from . import engines

    rows = engines.describe()
    print("%-22s %-6s %-8s %-26s %-8s %s" % ("模型", "页面", "引擎", "轨道", "采样率", "状态"))
    print("-" * 100)
    for r in rows:
        status = "可用" if not r["missing"] else "缺件：" + "；".join(r["missing"])
        print("%-22s %-6s %-8s %-26s %-8s %s" % (
            r["id"], r["page"], r["engine"], " ".join(r["tracks"]),
            r["sample_rate"], status))
    print("\nfftfix:", "已安装" if fftfix.status() else "未安装",
          "| cuda:", torch.cuda.is_available(),
          "|", torch.cuda.get_device_name(0) if torch.cuda.is_available() else "无 GPU")
    return 0


def cmd_separate(args):
    from . import audio, engines, registry

    model_id = engines.resolve(model_id=args.model, engine=args.engine)
    entry = registry.models().get(model_id, {})
    engine = engines.build(model_id)
    wanted = [s.strip() for s in args.tracks.split(",")] if args.tracks else None

    in_path = os.path.abspath(args.input)
    out_dir = os.path.abspath(args.out or os.path.join(os.path.dirname(in_path), "stemdeck_out"))
    base = os.path.splitext(os.path.basename(in_path))[0]

    print("模型：%s（%s）" % (entry.get("title", model_id), model_id))
    t0 = time.time()
    engine.load(device=args.device)
    t_load = time.time() - t0
    print("已加载：device=%s，采样率 %d Hz，耗时 %.1f s" % (engine.device, engine.sample_rate, t_load))

    wav, sr = audio.load_audio(in_path, engine.sample_rate)
    duration = wav.shape[1] / float(engine.sample_rate)
    print("输入：%s\n  时长 %.1f s；原采样率 %d → 引擎 %d" % (
        in_path, duration, sr, engine.sample_rate))

    last = [0.0]

    def progress(done, total):
        now = time.time()
        if now - last[0] > 0.5 or done >= total:
            last[0] = now
            print("  进度 %d/%d（%.0f%%）" % (done, total, 100.0 * done / max(total, 1)))

    t1 = time.time()
    stems = engine.separate(wav, progress=progress)
    stems = engine.filter_tracks(stems, wanted)
    t_sep = time.time() - t1

    os.makedirs(out_dir, exist_ok=True)
    paths = {}
    for key, tensor in stems.items():
        p = audio.save_wav(os.path.join(out_dir, "%s_%s.wav" % (base, key)),
                           tensor, engine.sample_rate, overwrite=args.overwrite)
        paths[key] = p
        peak = float(tensor.abs().max())
        print("  写出 %s（%.2f s，峰值 %.3f）" % (os.path.basename(p), tensor.shape[-1] / engine.sample_rate, peak))

    print("完成：分离 %.1f s，总 %.1f s，实时率 %.2fx（%.1f s 音频）" % (
        t_sep, t_sep + t_load, duration / t_sep if t_sep else 0, duration))
    if engine.device == "cuda":
        print("显存峰值 %.2f GB" % (torch.cuda.max_memory_allocated() / 1024 ** 3))
    print("输出目录：%s" % out_dir)
    if wanted and len(wanted) != len(stems):
        print("注意：请求轨道 %s，实际导出 %s" % (wanted, list(stems)))
    return 0


def cmd_gui(args):
    try:
        from .gui import app as gui_app
    except ImportError as exc:
        print("界面需要 PySide6：pip install PySide6（%s）" % exc)
        return 2
    return gui_app.run(files=args.files, out_dir=args.out, page=args.page,
                       model_id=args.model, device=args.device)


def build_parser():
    p = argparse.ArgumentParser(prog="stemdeck", description="分轨台")
    sub = p.add_subparsers(dest="cmd", required=True)

    pl = sub.add_parser("list", help="列出模型与可用性")
    pl.set_defaults(func=cmd_list)

    ps = sub.add_parser("separate", help="分离单个文件")
    ps.add_argument("input")
    ps.add_argument("--engine", choices=["bandit", "mdx23c", "demucs"])
    ps.add_argument("--model", help="模型 id，优先于 --engine")
    ps.add_argument("--out", help="输出目录，默认与输入同级的 stemdeck_out")
    ps.add_argument("--device", default="cuda", choices=["cuda", "cpu"])
    ps.add_argument("--tracks", help="只导出指定轨道，逗号分隔")
    ps.add_argument("--overwrite", action="store_true")
    ps.set_defaults(func=cmd_separate)

    pg = sub.add_parser("gui", help="打开图形界面")
    pg.add_argument("files", nargs="*", help="预填的输入文件")
    pg.add_argument("--out", help="预填输出目录")
    pg.add_argument("--page", default="film", choices=["film", "music"])
    pg.add_argument("--model", help="预选模型 id")
    pg.add_argument("--device", default="cuda", choices=["cuda", "cpu"])
    pg.set_defaults(func=cmd_gui)
    return p


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
