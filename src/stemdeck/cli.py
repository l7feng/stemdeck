# -*- coding: utf-8 -*-
"""命令行入口：先跑通后端，界面后接同一套接口。

    python -m stemdeck.cli list
    python -m stemdeck.cli separate 输入.wav --engine bandit --out 输出目录
    python -m stemdeck.cli separate 输入.wav --engine bandit --serve   # 经常驻服务
    python -m stemdeck.cli serve        # 起常驻服务（不加载 torch）
    python -m stemdeck.cli status       # 看服务与任务
    python -m stemdeck.cli stop         # 请服务退出
"""
import argparse
import os
import sys
import time


def _torch():
    """按需装 FFT 补丁并导入 torch。

    serve / status / stop 三个子命令不碰模型，所以不能在这里无条件导入 torch：
    服务端进程要保持轻，且不能自己占一份显存。
    """
    from . import fftfix

    fftfix.install()
    import torch

    return torch


def _fmt_tracks(tracks):
    return " / ".join("%s（%s）" % (k, v) for k, v in tracks)


def cmd_list(args):
    torch = _torch()
    from . import engines

    rows = engines.describe()
    print("%-22s %-6s %-8s %-26s %-8s %s" % ("模型", "页面", "引擎", "轨道", "采样率", "状态"))
    print("-" * 100)
    for r in rows:
        status = "可用" if not r["missing"] else "缺件：" + "；".join(r["missing"])
        print("%-22s %-6s %-8s %-26s %-8s %s" % (
            r["id"], r["page"], r["engine"], " ".join(r["tracks"]),
            r["sample_rate"], status))
    # 闸门与 worker._op_info 同口径：is_available() 为真但 device_count() 为 0
    # 时，get_device_name(0) 会直接抛异常。
    cuda = bool(torch.cuda.is_available() and torch.cuda.device_count() > 0)
    print("\nfftfix:", "已安装" if _fftfix_status() else "未安装",
          "| cuda:", cuda,
          "|", torch.cuda.get_device_name(0) if cuda else "无 GPU")
    _list_generators()
    return 0


def _list_generators():
    """Woosh 生成模型（另一套环境，单独列）。"""
    from .sfx import catalog

    rows = catalog.describe()
    if not rows:
        return
    print("\n生成模型（Woosh，文字/视频 → 音效）：")
    print("%-16s %-14s %-8s %-8s %s" % ("模型", "类型", "采样率", "时长", "状态"))
    print("-" * 100)
    for r in rows:
        status = "可用" if not r["missing"] else "缺件：" + "；".join(r["missing"])
        print("%-16s %-14s %-8s %-8s %s" % (
            r["id"], r["kind_label"], r["sample_rate"],
            "%.1f s" % (r["seconds"] or 0), status))


def _fftfix_status():
    from . import fftfix

    return fftfix.status()


def cmd_separate(args):
    if args.serve:
        return _separate_via_serve(args)

    torch = _torch()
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


def _separate_via_serve(args):
    """经常驻服务执行：证明服务可被「第二个前端」复用。"""
    from . import client as client_mod

    params = {
        "input": args.input,
        "out_dir": args.out,
        "model_id": args.model,
        "engine": args.engine,
        "tracks": args.tracks,
        "device": args.device,
        "overwrite": args.overwrite,
        "client": "cli",
    }
    last = [0.0]

    def on_progress(job_id, data):
        now = time.time()
        if now - last[0] > 0.5 or data.get("done") == data.get("total"):
            last[0] = now
            eta = data.get("eta")
            print("  进度 %d/%d（%.0f%%）%s" % (
                data.get("done", 0), data.get("total", 0), data.get("percent", 0.0),
                "，剩余约 %.0f s" % eta if eta else ""))

    def on_state(job_id, data):
        state = data.get("state")
        if state and state != "queued":
            print("  状态：%s" % state)

    def on_warning(job_id, data):
        # 审查 F42：warning 必须显式打印，不能悄悄跑 CPU 还不告诉用户
        print("  警告：%s" % (data.get("message") or ""))

    try:
        job = client_mod.run_job(on_progress=on_progress,
                                 on_state=on_state, on_warning=on_warning, **params)
    except client_mod.ServeError as exc:
        print("经服务分离失败［%s］：%s" % (exc.code, exc.message))
        if exc.hint:
            print(exc.hint)
        return 3

    if job.get("state") != "done":
        err = job.get("error") or {}
        print("任务未完成（%s）：%s" % (job.get("state"), err.get("message") or job.get("note")))
        if err.get("hint"):
            print(err["hint"])
        return 4

    # 任务自带的 warnings 也要打（事件可能没赶上回调）
    for text in job.get("warnings") or []:
        print("警告：%s" % text)

    for out in job.get("outputs", []):
        print("  写出 %s（%.2f s，峰值 %.3f）" % (
            out["name"], out.get("seconds") or 0.0, out.get("peak") or 0.0))
    timing = job.get("timing") or {}
    print("完成：分离 %.1f s，实时率 %.2fx（%.1f s 音频）" % (
        timing.get("separate", 0.0), timing.get("realtime", 0.0),
        timing.get("duration", 0.0)))
    if timing.get("vram_peak_gb"):
        print("显存峰值 %.2f GB" % timing["vram_peak_gb"])
    print("输出目录：%s" % job["params"]["out_dir"])
    return 0


def cmd_serve(args):
    from . import serve

    cfg = serve.ServeConfig(
        host=args.host, port=args.port, device=args.device,
        idle_timeout=args.idle_timeout, cancel_grace=args.cancel_grace,
        max_sessions=getattr(args, "max_sessions", 16),
        handshake_timeout=getattr(args, "handshake_timeout", 10.0),
        log_file=args.log_file, log_level=args.log_level)
    server = serve.Server(cfg)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        server.stop()
    return 0


def _print_job(job):
    print("任务 %s：%s" % (job.get("id"), job.get("state")))
    params = job.get("params") or {}
    print("  模型 %s（%s），输入 %s" % (params.get("model_id"), params.get("device"),
                                 params.get("input")))
    prog = job.get("progress") or {}
    if prog.get("total"):
        print("  进度 %d/%d（%.1f%%）" % (prog.get("done", 0), prog["total"],
                                  prog.get("percent", 0.0)))
    for out in job.get("outputs", []):
        print("  输出 %s → %s" % (out["key"], out["path"]))
    err = job.get("error")
    if err:
        print("  错误［%s］%s" % (err.get("code"), err.get("message")))
        if err.get("hint"):
            print("  提示：%s" % err["hint"])
    if job.get("note"):
        print("  备注：%s" % job["note"])


def cmd_status(args):
    from . import client as client_mod

    try:
        with client_mod.Client(client="cli") as cli:
            if args.job:
                _print_job(cli.status(args.job)["job"])
                return 0
            st = cli.status()
            jobs = cli.jobs(limit=args.limit)["jobs"]
    except client_mod.ServeError as exc:
        print("服务不可用：%s" % exc.message)
        if exc.hint:
            print(exc.hint)
        return 3

    worker = st.get("worker") or {}
    print("服务 pid %s，已运行 %.1f s，协议 v%s" % (st["pid"], st["uptime"],
                                          st["protocol"]))
    print("默认设备 %s，空载卸载 %.0f s，取消宽限 %.0f s" % (
        st["device"], st["idle_timeout"], st["cancel_grace"]))
    if worker.get("running"):
        print("推理子进程 pid %s：模型 %s（%s，%s Hz），%s，空载 %.1f s" % (
            worker.get("pid"), worker.get("model"), worker.get("device"),
            worker.get("sample_rate"), "忙" if worker.get("busy") else "空闲",
            worker.get("idle_seconds") or 0.0))
    else:
        print("推理子进程：未运行（模型已卸载）")
    queue_info = st.get("queue") or {}
    print("队列：运行中 %s，排队 %d 个" % (queue_info.get("running") or "无",
                                len(queue_info.get("pending") or [])))
    gpu = st.get("gpu")
    if gpu:
        print("显存：%d / %d MiB（%s）" % (gpu["used_mib"], gpu["total_mib"], gpu["name"]))
    env = st.get("env") or {}
    if env:
        print("环境：torch %s，cuda %s，%s" % (env.get("torch"), env.get("cuda"),
                                        env.get("gpu") or "无 GPU"))
    if jobs:
        print("最近任务：")
        for job in jobs:
            print("  %s  %-9s %s" % (job["id"], job["state"],
                                   (job.get("params") or {}).get("model_id")))
    return 0


def cmd_stop(args):
    from . import client as client_mod

    try:
        with client_mod.Client(client="cli") as cli:
            cli.shutdown()
    except client_mod.ServeError as exc:
        print("服务不可用：%s" % exc.message)
        if exc.hint:
            print(exc.hint)
        return 3
    print("已请求服务停止")
    return 0


def cmd_gui(args):
    _torch()
    try:
        from .gui import app as gui_app
    except ImportError as exc:
        print("界面需要 PySide6：pip install PySide6（%s）" % exc)
        return 2
    return gui_app.run(files=args.files, out_dir=args.out, page=args.page,
                       model_id=args.model, device=args.device)


def cmd_sfx(args):
    """音效生成：给了 --prompt / --video 就无界面跑，否则开窗口。"""
    model_id = args.model
    from .sfx import catalog

    row = next((r for r in catalog.describe() if r["id"] == model_id), None)
    if row is None:
        print("未登记的生成模型：%s（可选：%s）" % (
            model_id, ", ".join(r["id"] for r in catalog.describe())))
        return 2

    want_video = bool(args.video)
    if not args.prompt and not want_video:
        from .gui import sfx as sfx_gui

        return sfx_gui.run(model_id=model_id, out_dir=args.out or None,
                           mode="v2a" if row["kind"] == "v2a" else "t2a",
                           device=args.device)

    if row["missing"]:
        print("模型不可用：" + "；".join(row["missing"]))
        return 2
    if row["kind"] == "v2a" and not want_video:
        print("这个模型要视频：加 --video 路径")
        return 2
    if row["kind"] == "t2a" and want_video:
        print("这个模型只吃文字：去掉 --video，或换 woosh_vflow / woosh_dvflow")
        return 2

    from . import sfx

    bridge = sfx.SfxBridge(on_stderr=lambda s: print("  [woosh] %s" % s))
    prompt = args.prompt or ""

    def on_event(ev):
        kind = ev.get("ev")
        if kind == "stage":
            print("  %s" % ev.get("msg"))
        elif kind == "log":
            msg = ev.get("msg") or ""
            if msg and not msg.startswith("积分"):
                print("  %s" % msg)
        elif kind == "result":
            print("  写出 %s（%.2f s）" % (ev.get("path"), ev.get("seconds") or 0))
        elif kind == "loaded":
            print("  模型就绪：%.1f s，显存 %s" % (
                ev.get("seconds") or 0, ev.get("vram") or "—"))

    try:
        bridge.start()
        if args.zh and not prompt:
            print("翻译中文描述…")
            prompt = bridge.translate(args.zh)
            print("  → %s" % prompt)
        base_dir = (os.path.dirname(os.path.abspath(args.video)) if want_video
                    else os.getcwd())
        out_dir = os.path.abspath(args.out or os.path.join(base_dir, "stemdeck_sfx"))
        os.makedirs(out_dir, exist_ok=True)
        prefix = "%s_%s" % (args.prefix or "sfx", time.strftime("%Y%m%d-%H%M%S"))
        print("模型：%s（%s）" % (row["title"], model_id))
        bridge.load(model_id, device=args.device, on_event=on_event)
        bridge.generate(model_id, on_event=on_event, prompt=prompt,
                        batch=args.batch, cfg=args.cfg, seed=args.seed,
                        out_dir=out_dir, prefix=prefix, device=args.device,
                        video=args.video, start=args.start)
        print("输出目录：%s" % out_dir)
        print("完成。")
    except sfx.SfxError as exc:
        print("失败：%s" % exc.message)
        if exc.hint:
            print("提示：%s" % exc.hint)
        return 3
    except sfx.SfxCancelled:
        print("已取消。")
        return 4
    finally:
        bridge.close()
    return 0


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
    ps.add_argument("--serve", action="store_true",
                    help="经常驻服务执行（服务未启动会明确报错，不静默重试）")
    ps.set_defaults(func=cmd_separate)

    pg = sub.add_parser("gui", help="打开图形界面")
    pg.add_argument("files", nargs="*", help="预填的输入文件")
    pg.add_argument("--out", help="预填输出目录")
    pg.add_argument("--page", default="film", choices=["film", "music"])
    pg.add_argument("--model", help="预选模型 id")
    pg.add_argument("--device", default="cuda", choices=["cuda", "cpu"])
    pg.set_defaults(func=cmd_gui)

    pf = sub.add_parser("sfx", help="音效生成（Woosh）：不带提示词就开窗口")
    pf.add_argument("--prompt", help="英文提示词；给了就无界面直接生成")
    pf.add_argument("--zh", help="中文描述，自动翻译成英文后生成（需要联网）")
    pf.add_argument("--model", default="woosh_flow",
                    help="woosh_flow / woosh_dflow / woosh_vflow / woosh_dvflow")
    pf.add_argument("--video", default="", help="视频路径（v2a 模型必填）")
    pf.add_argument("--start", type=float, default=0.0, help="视频从第几秒开始取 8 s")
    pf.add_argument("--out", help="输出目录，默认 <视频目录或当前目录>/stemdeck_sfx")
    pf.add_argument("--prefix", default="sfx", help="文件名前缀，自动接时间戳")
    pf.add_argument("--batch", type=int, default=1, help="生成数量 1–8（仅文本模式）")
    pf.add_argument("--cfg", type=float, default=4.5, help="提示词引导强度")
    pf.add_argument("--seed", type=int, default=-1, help="-1 为随机")
    pf.add_argument("--device", default="cuda", choices=["cuda", "cpu"])
    pf.set_defaults(func=cmd_sfx)

    pv = sub.add_parser("serve", help="起常驻服务（回环 TCP＋令牌握手）")
    pv.add_argument("--host", default="127.0.0.1")
    pv.add_argument("--port", type=int, default=0, help="0＝自动挑空闲端口")
    pv.add_argument("--device", default="cuda", choices=["cuda", "cpu"])
    pv.add_argument("--idle-timeout", type=float, default=600.0,
                    help="空载多少秒后卸载模型；0＝不卸载")
    pv.add_argument("--cancel-grace", type=float, default=5.0,
                    help="软取消超期多少秒后硬杀推理子进程")
    pv.add_argument("--max-sessions", type=int, default=16,
                    help="并发连接上限；超过的连接直接回 too_many_sessions 并关闭")
    pv.add_argument("--handshake-timeout", type=float, default=10.0,
                    help="握手限时：连上之后多少秒内必须发 hello")
    pv.add_argument("--log-file", default="", help="默认 <运行期目录>/serve.log")
    pv.add_argument("--log-level", default="info",
                    choices=["debug", "info", "warn", "error"])
    pv.set_defaults(func=cmd_serve)

    pt = sub.add_parser("status", help="看服务、显存与任务")
    pt.add_argument("--job", help="只看某个任务号")
    pt.add_argument("--limit", type=int, default=10)
    pt.set_defaults(func=cmd_status)

    px = sub.add_parser("stop", help="请服务退出")
    px.set_defaults(func=cmd_stop)
    return p


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
