# -*- coding: utf-8 -*-
"""推理子进程（worker）。

服务端进程不导入 torch：模型加载与推理全部在这里跑。好处三条——
  * CUDA 硬崩（本机 cuFFT 0xC0000005）只死子进程，服务端还活着，任务以明确错误收场；
  * 取消可以先软取消（引擎的 cancel 回调），超期由服务端硬杀整个进程树；
  * 模型常驻：同一模型连续任务不重复加载；空闲超时由服务端关掉本进程，显存随之回落。

与父进程用 stdin/stdout 走 JSON 行。协议独占一个 dup 出来的 stdout，
之后任何 print（含第三方库）都改走 stderr，不会污染协议。

父 → 子：{"op":"info"|"load"|"run"|"cancel"|"shutdown", ...}
子 → 父：{"event":"ready"|"info"|"loaded"|"stage"|"input"|"progress"|"warning"|
                  "result"|"cancelled"|"error"|"bye", ...}
"""
import ctypes
import hashlib
import os
import queue
import shutil
import sys
import threading
import time
import traceback

from . import proto

# 协议独占 dup 出来的 stdout；fd 1 改指 stderr。
_PROTO_FD = os.dup(1)
os.dup2(2, 1)
sys.stdout = sys.stderr
_OUT = os.fdopen(_PROTO_FD, "wb", buffering=0)

_OPS = queue.Queue()
_CANCEL = threading.Event()
_CANCEL_JOBS = set()
_CANCEL_LOCK = threading.Lock()
_CURRENT_JOB = [None]

# 读线程必须「轮询」，不能阻塞在 stdin 的 readline 上。
# 本机（Windows + Python 3.9）实测：只要进程里有一个线程卡在管道读调用上，主线程
# import 扩展模块（scipy 的 Fortran 扩展、ARPACK 等）就会死锁——CPU 时间与读字节数
# 都停住，模型永远停在 loading。先用 PeekNamedPipe 看有没有数据，没有就睡一小会儿
# 再看，读线程从不阻塞，问题就没了（实测加载 bandit 从「永不完成」变成 3 秒）。
POLL_SECONDS = 0.05
_PIPE_CHUNK = 1 << 16

if os.name == "nt":
    import msvcrt

    _K32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _K32.PeekNamedPipe.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulong,
                                   ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong),
                                   ctypes.c_void_p]
    _K32.PeekNamedPipe.restype = ctypes.c_int
    try:
        _STDIN_HANDLE = ctypes.c_void_p(msvcrt.get_osfhandle(0))
    except OSError:
        _STDIN_HANDLE = None
else:
    _K32 = None
    _STDIN_HANDLE = None


class _State(object):
    engine = None
    key = None            # (model_id, device)
    loaded = None         # 最近一次 loaded 事件的 data


S = _State()


def emit(obj):
    try:
        _OUT.write(proto.encode(obj))
    except (OSError, ValueError):
        pass


def _sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for block in iter(lambda: fh.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def _read_available():
    """非阻塞地读 stdin。

    返回 bytes（b"" 表示对端已关闭，即 EOF），None 表示暂时没有数据。
    """
    if _K32 is not None and _STDIN_HANDLE is not None:
        avail = ctypes.c_ulong(0)
        ok = _K32.PeekNamedPipe(_STDIN_HANDLE, None, 0, None,
                                ctypes.byref(avail), None)
        if ok:
            if not avail.value:
                time.sleep(POLL_SECONDS)
                return None
            try:
                return os.read(0, min(int(avail.value), _PIPE_CHUNK))
            except OSError:
                return b""
        # 写端已关（父进程没了）时 PeekNamedPipe 失败；读一次确认是 EOF 还是别的原因。
        try:
            return os.read(0, _PIPE_CHUNK)
        except OSError:
            return b""
    import select

    try:
        ready, _, _ = select.select([0], [], [], POLL_SECONDS)
    except (OSError, ValueError):
        return b""
    if not ready:
        return None
    try:
        return os.read(0, _PIPE_CHUNK)
    except OSError:
        return b""


def _handle_line(line):
    try:
        msg = proto.decode(line)
    except proto.ProtocolError:
        return
    op = msg.get("op")
    if op == "cancel":
        with _CANCEL_LOCK:
            jid = msg.get("job_id") or "*"
            _CANCEL_JOBS.add(jid)
            if _CURRENT_JOB[0] is not None and jid in ("*", _CURRENT_JOB[0]):
                _CANCEL.set()
        return
    _OPS.put(msg)


def _reader():
    """读父进程指令。cancel 不排队，立刻置位（长任务要能马上停）。

    读法见 _read_available：轮询而不是阻塞读，否则主线程 import 扩展模块会死锁。
    """
    buf = b""
    while True:
        chunk = _read_available()
        if chunk is None:
            continue
        if not chunk:
            break
        buf += chunk
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            _handle_line(line)
        if len(buf) > proto.MAX_LINE:
            buf = b""          # 超长残行直接丢，不让它无限增长
    if buf.strip():
        _handle_line(buf)
    # 父进程没了（stdin 关闭）：正在跑的任务立刻取消，别让孤儿子进程继续占显存。
    with _CANCEL_LOCK:
        _CANCEL.set()
    _OPS.put({"op": "_eof"})


def _release(torch):
    if S.engine is not None:
        S.engine = None
        S.key = None
        S.loaded = None
        if torch.cuda.is_available():
            torch.cuda.empty_cache()


def _op_info(msg, torch, fftfix):
    # P3：只看 is_available() 不够——本机实测过 is_available() 为真但 device_count() 为 0
    # 的环境，这时 get_device_name(0) 会直接抛异常，worker 报不出环境信息。
    cuda = bool(torch.cuda.is_available() and torch.cuda.device_count() > 0)
    emit({"event": "info", "req": msg.get("id"), "data": {
        "pid": os.getpid(),
        "python": sys.version.split()[0],
        "torch": torch.__version__,
        "cuda": cuda,
        "gpu": torch.cuda.get_device_name(0) if cuda else "",
        "fftfix": bool(fftfix.status()),
    }})


def _op_load(msg, torch, engines, registry):
    model_id = msg["model_id"]
    device = msg.get("device") or "cuda"
    key = (model_id, device)
    if S.engine is not None and S.key == key:
        emit({"event": "loaded", "req": msg.get("id"), "model_id": model_id,
              "device": S.engine.device, "sample_rate": S.engine.sample_rate,
              "seconds": 0.0, "cached": True})
        return

    _release(torch)
    missing = registry.check(model_id)
    if missing:
        raise RuntimeError("模型不可用：" + "；".join(missing))

    t0 = time.time()
    engine = engines.build(model_id)
    engine.load(device=device)
    S.engine, S.key = engine, key
    S.loaded = {"model_id": model_id, "device": engine.device,
                "sample_rate": int(engine.sample_rate), "seconds": time.time() - t0}
    emit({"event": "loaded", "req": msg.get("id"), "model_id": model_id,
          "device": engine.device, "sample_rate": int(engine.sample_rate),
          "seconds": time.time() - t0, "cached": False})


def _op_run(msg, torch, audio, Cancelled):
    """跑一个任务。任何异常（含取消、父进程消失）都自己清掉临时目录。

    服务端正常时也会清，但服务端被强杀时没人清——半成品不能留在输出目录里。
    """
    tmp_dir = msg["job"].get("tmp_dir") or ""
    try:
        _op_run_inner(msg, torch, audio, Cancelled)
    except BaseException:
        if tmp_dir:
            shutil.rmtree(tmp_dir, ignore_errors=True)
        raise


def _op_run_inner(msg, torch, audio, Cancelled):
    job = msg["job"]
    jid = job["job_id"]
    engine = S.engine
    if engine is None:
        raise RuntimeError("模型未加载，无法执行任务")
    want = (job.get("model_id"), job.get("device"))
    if S.key != want:
        raise RuntimeError("已加载模型 %r 与任务要求 %r 不一致" % (S.key, want))

    with _CANCEL_LOCK:
        _CURRENT_JOB[0] = jid
        _CANCEL.clear()
        pending = jid in _CANCEL_JOBS or "*" in _CANCEL_JOBS
        _CANCEL_JOBS.discard(jid)
        if pending:
            _CANCEL.set()

    t_all = time.time()
    if torch.cuda.is_available():
        torch.cuda.reset_peak_memory_stats()

    emit({"event": "stage", "job_id": jid, "stage": "decoding"})
    wav, sr = audio.load_audio(job["input"], engine.sample_rate)
    duration = wav.shape[1] / float(engine.sample_rate)
    emit({"event": "input", "job_id": jid, "duration": duration,
          "sample_rate": int(engine.sample_rate), "source_rate": int(sr)})
    if _CANCEL.is_set():
        raise Cancelled()

    last = [0.0]

    def progress(done, total):
        now = time.time()
        if now - last[0] >= 0.2 or done >= total:
            last[0] = now
            emit({"event": "progress", "job_id": jid, "done": int(done),
                  "total": int(total)})

    emit({"event": "stage", "job_id": jid, "stage": "separating"})
    t_sep = time.time()
    stems = engine.separate(wav, progress=progress, cancel=lambda: _CANCEL.is_set())
    if _CANCEL.is_set():
        raise Cancelled()
    stems = engine.filter_tracks(stems, job.get("tracks"))
    if not stems:
        raise RuntimeError("所选轨道与该引擎输出不匹配：%s" % job.get("tracks"))
    sep_seconds = time.time() - t_sep

    # 审查 F18：写盘阶段也要看取消位。推理刚结束就被取消时，别再白写一遍磁盘，
    # 更不能写完还当成功交给服务端转正。
    if _CANCEL.is_set():
        raise Cancelled()
    emit({"event": "stage", "job_id": jid, "stage": "writing"})
    t_write = time.time()
    tmp_dir = job["tmp_dir"]
    os.makedirs(tmp_dir, exist_ok=True)
    base = os.path.splitext(os.path.basename(job["input"]))[0]
    outputs = []
    for key, tensor in stems.items():
        if _CANCEL.is_set():          # 每一轨写之前都看一眼
            raise Cancelled()
        name = proto.final_name(job["out_dir"], base, key, job.get("overwrite", False))
        tmp_path = os.path.join(tmp_dir, name)
        audio.save_wav(tmp_path, tensor, engine.sample_rate, overwrite=True)
        outputs.append({
            "key": key,
            "name": name,
            "tmp": tmp_path,
            "seconds": float(tensor.shape[-1]) / float(engine.sample_rate),
            "peak": float(tensor.abs().max()),
            "sha256": _sha256(tmp_path),
        })
    write_seconds = time.time() - t_write
    if _CANCEL.is_set():              # 写完再查一次：取消落在最后一轨时也不报 result
        raise Cancelled()

    timing = {
        "separate": sep_seconds,
        "write": write_seconds,
        "total": time.time() - t_all,
        "duration": duration,
        "realtime": duration / sep_seconds if sep_seconds else 0.0,
    }
    if torch.cuda.is_available():
        timing["vram_peak_gb"] = torch.cuda.max_memory_allocated() / 1024 ** 3
    emit({"event": "result", "job_id": jid, "outputs": outputs, "timing": timing})


def main(argv=None):
    # 排查卡死用：设 STEMDECK_WORKER_FAULTHANDLER=30 就每 30 秒把各线程栈打到 stderr
    # （服务端会转成 worker_stderr 日志）。不设就不启用。
    _dbg = os.environ.get("STEMDECK_WORKER_FAULTHANDLER")
    if _dbg:
        import faulthandler
        faulthandler.dump_traceback_later(float(_dbg), repeat=True, file=sys.stderr)

    from . import fftfix

    fftfix.install()

    import torch
    from . import audio, engines, registry
    from .engines.base import Cancelled

    emit({"event": "ready", "pid": os.getpid()})
    threading.Thread(target=_reader, name="worker-reader", daemon=True).start()

    while True:
        msg = _OPS.get()
        op = msg.get("op")
        if op in ("_eof", "shutdown"):
            emit({"event": "bye"})
            break
        jid = (msg.get("job") or {}).get("job_id")
        try:
            if op == "info":
                _op_info(msg, torch, fftfix)
            elif op == "load":
                _op_load(msg, torch, engines, registry)
            elif op == "run":
                _op_run(msg, torch, audio, Cancelled)
            else:
                emit({"event": "error", "req": msg.get("id"),
                      "message": "未知指令：%r" % op})
        except Cancelled:
            emit({"event": "cancelled", "job_id": jid})
        except Exception as exc:  # 失败显式化：原文 + 栈，不静默
            emit({"event": "error", "job_id": jid, "req": msg.get("id"),
                  "message": "%s: %s" % (type(exc).__name__, exc),
                  "traceback": traceback.format_exc()})
        finally:
            with _CANCEL_LOCK:
                _CURRENT_JOB[0] = None
    _release(torch)
    return 0


if __name__ == "__main__":
    sys.exit(main())
