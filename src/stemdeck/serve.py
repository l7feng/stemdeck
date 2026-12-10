# -*- coding: utf-8 -*-
"""常驻服务：stemdeck serve。

服务端进程刻意不导入 torch —— 模型加载与推理都在 worker 子进程里（见 worker.py）。
本模块只负责：回环 TCP 监听、令牌握手、JSON 行协议、GPU 串行任务队列、
进度／状态事件广播、取消（软取消＋超期硬杀进程树）、模型常驻与空闲卸载、结构化日志。

    python -m stemdeck.cli serve --idle-timeout 600

设计要点（对应 Plan S1 与 Implement.md「技术防线」）：
  * 只监听 127.0.0.1；第一条消息必须是带令牌的 hello，通过后才发会话号；
  * 任务串行执行（GPU 一次只跑一个），多客户端排队；
  * 输出先写 out_dir 下的临时目录，成功才移入正式文件名，失败／取消整目录删除，
    所以输出目录里不会留半成品；
  * 取消先发软取消给子进程，超过 cancel_grace 仍不停就杀整个进程树；
  * 模型常驻在子进程里，空载超过 idle_timeout 就关掉子进程，显存随之回落；
  * 一切失败显式化：模型缺失、子进程崩溃、服务被杀，客户端都拿到可复制的诊断信息。
"""
import argparse
import collections
import dataclasses
import hmac
import json
import os
import queue
import shutil
import socket
import subprocess
import sys
import threading
import time
import traceback

from . import catalog, proto, registry


class _Deferred(object):
    """dispatch 的返回值哨兵：应答已登记，稍后由执行线程或 janitor 发出。"""

    def __repr__(self):
        return "<DEFERRED>"


DEFERRED = _Deferred()


class WorkerGone(RuntimeError):
    """推理子进程不在了（退出或被杀）。"""


class WorkerError(RuntimeError):
    def __init__(self, message, traceback_text=None):
        super().__init__(message)
        self.traceback_text = traceback_text


# -- 配置 ---------------------------------------------------------------

@dataclasses.dataclass
class ServeConfig:
    host: str = proto.DEFAULT_HOST
    port: int = proto.DEFAULT_PORT
    device: str = "cuda"
    idle_timeout: float = proto.DEFAULT_IDLE_TIMEOUT
    cancel_grace: float = proto.DEFAULT_CANCEL_GRACE
    load_timeout: float = 900.0
    spawn_timeout: float = 300.0
    max_queue: int = 32
    handshake_timeout: float = 10.0   # 连上之后多久内必须完成 hello（审查 F2）
    max_sessions: int = 16             # 并发连接上限（审查 F2）
    log_file: str = ""
    log_level: str = "info"
    token: str = ""
    worker_argv: list = None      # None → [sys.executable, "-m", "stemdeck.worker"]


# -- 结构化日志 ---------------------------------------------------------

class JsonLogger(object):
    """JSON 行日志：一行一个对象，字段固定 ts/level/event/msg/pid + 附加字段。"""

    LEVELS = {"debug": 10, "info": 20, "warn": 30, "error": 40}

    def __init__(self, stream=None, path=None, level="info"):
        self.stream = stream if stream is not None else sys.stderr
        self.path = path
        self.threshold = self.LEVELS.get(level, 20)
        self.lock = threading.Lock()

    def log(self, level, event, msg="", **data):
        if self.LEVELS.get(level, 20) < self.threshold:
            return
        rec = {"ts": proto.iso_now(), "level": level, "event": event,
               "msg": msg, "pid": os.getpid()}
        for key, val in data.items():
            if val is not None:
                rec[key] = val
        line = json.dumps(rec, ensure_ascii=False, default=str)
        with self.lock:
            try:
                self.stream.write(line + "\n")
                self.stream.flush()
            except Exception:
                pass
            if self.path:
                try:
                    with open(self.path, "a", encoding="utf-8") as fh:
                        fh.write(line + "\n")
                except OSError:
                    pass

    def debug(self, event, msg="", **data):
        self.log("debug", event, msg, **data)

    def info(self, event, msg="", **data):
        self.log("info", event, msg, **data)

    def warn(self, event, msg="", **data):
        self.log("warn", event, msg, **data)

    def error(self, event, msg="", **data):
        self.log("error", event, msg, **data)


def gpu_info():
    """读 nvidia-smi（服务端不导入 torch，显存只能从外面看）。"""
    try:
        out = subprocess.run(
            ["nvidia-smi", "--query-gpu=name,memory.used,memory.total",
             "--format=csv,noheader,nounits"],
            capture_output=True, text=True, timeout=10,
            creationflags=0x08000000 if os.name == "nt" else 0)
        if out.returncode != 0:
            return None
        line = out.stdout.strip().splitlines()[0]
        name, used, total = [p.strip() for p in line.split(",")]
        return {"name": name, "used_mib": int(float(used)),
                "total_mib": int(float(total))}
    except Exception:
        return None


# -- 会话 ---------------------------------------------------------------

_CLOSE = object()          # 写线程的收尾哨兵


class Session(object):
    """一个客户端连接。

    应答与事件走**两条通道**（审查 F8）：
      * ``respq`` 无界 —— 应答永不丢。wait 的终态回包、shutdown 回执、握手错误都在这里，
        慢客户端把事件队列灌满也不会把它们挤掉（否则客户端会永久挂着）。
      * ``evq`` 有界（``EVENT_QUEUE_SIZE``）—— 进度/状态事件可以丢，丢了计数并告警，
        慢客户端不能把服务拖死。

    写线程每次循环先看应答再看事件：应答优先，事件也不会饿死。
    """

    EVENT_QUEUE_SIZE = 4096
    RESP_QUEUE_WARN = 1000          # 应答积压到这个量级就告警（说明客户端基本不读）
    RESP_QUEUE_HARD = 100000        # 再多就判定客户端已死：关连接，不让内存无限涨

    def __init__(self, sid, sock, addr, logger):
        self.id = sid
        self.sock = sock
        self.addr = addr
        self.log = logger
        self.authed = False
        self.client = ""
        self.closed = threading.Event()
        self.respq = queue.Queue()                       # 应答：无界，不丢
        self.evq = queue.Queue(maxsize=self.EVENT_QUEUE_SIZE)   # 事件：有界，可丢
        self.dropped = 0
        self._writer = None

    def start(self):
        self._writer = threading.Thread(target=self._write_loop,
                                        name="sess-%s" % self.id, daemon=True)
        self._writer.start()

    def send_response(self, msg):
        """应答：永不丢。客户端已经断开时返回 False。"""
        if self.closed.is_set():
            return False
        self.respq.put(msg)
        pending = self.respq.qsize()
        if pending == self.RESP_QUEUE_WARN or pending % (self.RESP_QUEUE_WARN * 10) == 0:
            self.log.warn("session_response_backlog", session=self.id, pending=pending)
        if pending > self.RESP_QUEUE_HARD:
            self.log.error("session_response_overflow", session=self.id, pending=pending,
                           note="客户端长期不读应答，关闭连接")
            self.close()
            return False
        return True

    def send_event(self, msg):
        """事件：队列满就丢，丢了要计数告警。"""
        if self.closed.is_set():
            return False
        try:
            self.evq.put_nowait(msg)
            return True
        except queue.Full:
            self.dropped += 1
            if self.dropped in (1, 100) or self.dropped % 1000 == 0:
                self.log.warn("session_event_dropped", session=self.id,
                              dropped=self.dropped)
            return False

    def send(self, msg):
        """按消息形状自动分通道：有 ``event`` 的是事件，其余（应答/错误）走应答通道。"""
        if "event" in msg and "ok" not in msg:
            return self.send_event(msg)
        return self.send_response(msg)

    def _write_loop(self):
        while True:
            try:
                item = self.respq.get_nowait()          # 应答优先
            except queue.Empty:
                try:
                    item = self.evq.get(timeout=0.05)   # 没有应答就等事件
                except queue.Empty:
                    continue
            if item is _CLOSE:
                break
            try:
                self.sock.sendall(proto.encode(item))
            except (OSError, ValueError) as exc:
                self.log.warn("session_write_failed", session=self.id, error=str(exc))
                break
        self.closed.set()

    def close(self):
        if self.closed.is_set():
            return
        self.closed.set()
        self.respq.put(_CLOSE)          # 无界队列，不会因为满而丢哨兵
        if self._writer is not None:
            self._writer.join(timeout=2.0)   # 先让队列里的消息发完
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass


# -- 推理子进程句柄 -----------------------------------------------------

class WorkerHandle(object):
    def __init__(self, argv, env, logger):
        self.log = logger
        self.argv = list(argv)
        self.env = env
        self.events = queue.Queue()
        self.alive = False
        self.pid = None
        self.started = 0.0
        self.model_key = None
        self.loaded = None
        self._lock = threading.Lock()
        self.proc = subprocess.Popen(
            self.argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, env=self.env,
            creationflags=0x08000000 if os.name == "nt" else 0,
            start_new_session=(os.name != "nt"))
        self.pid = self.proc.pid
        self.alive = True
        self.started = time.time()
        threading.Thread(target=self._pump_stdout, name="worker-out", daemon=True).start()
        threading.Thread(target=self._pump_stderr, name="worker-err", daemon=True).start()

    def _pump_stdout(self):
        try:
            for raw in self.proc.stdout:
                try:
                    msg = proto.decode(raw)
                except proto.ProtocolError:
                    self.log.warn("worker_stdout_garbage",
                                  raw=raw[:200].decode("utf-8", "replace"))
                    continue
                self.events.put(msg)
        except Exception as exc:
            self.log.warn("worker_stdout_error", error=str(exc))
        finally:
            self.alive = False
            self.events.put({"event": "_eof"})

    def _pump_stderr(self):
        try:
            for raw in self.proc.stderr:
                text = raw.decode("utf-8", "replace").rstrip()
                if text:
                    self.log.warn("worker_stderr", line=text)
        except Exception:
            pass

    def send(self, obj):
        if self.proc is None:
            raise WorkerGone("推理子进程已退出")
        data = proto.encode(obj)
        with self._lock:
            try:
                self.proc.stdin.write(data)
                self.proc.stdin.flush()
            except (OSError, ValueError) as exc:
                raise WorkerGone("写推理子进程失败：%s" % exc)

    def next_event(self, timeout=0.5):
        try:
            return self.events.get(timeout=timeout)
        except queue.Empty:
            return None

    def exit_code(self):
        try:
            return self.proc.poll()
        except Exception:
            return None

    def kill_tree(self):
        """杀掉整个进程树：venv 的 python.exe 会再拉起真正的 python39，只杀父进程会留残留。"""
        if self.proc is None:
            return
        pid = self.pid
        try:
            if os.name == "nt":
                subprocess.run(["taskkill", "/F", "/T", "/PID", str(pid)],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                               creationflags=0x08000000)
            else:
                import signal
                try:
                    os.killpg(os.getpgid(pid), signal.SIGKILL)
                except Exception:
                    self.proc.kill()
        except Exception as exc:
            self.log.warn("worker_kill_failed", pid=pid, error=str(exc))
        try:
            self.proc.wait(timeout=15)
        except Exception:
            pass
        self.alive = False
        self._close_pipes()

    def _close_pipes(self):
        for stream in (self.proc.stdin, self.proc.stdout, self.proc.stderr):
            try:
                if stream is not None:
                    stream.close()
            except Exception:
                pass

    def dispose(self):
        """子进程已死或启动失败时：确保进程树清干净、管道关掉（不留句柄泄漏）。"""
        if self.proc is None:
            return
        if self.exit_code() is None:
            self.kill_tree()
        else:
            self.alive = False
            self._close_pipes()

    def close(self, grace=5.0):
        """先请子进程自己退出（释放显存），超期再杀进程树。"""
        if self.proc is None:
            return
        try:
            self.send({"op": "shutdown"})
        except WorkerGone:
            pass
        try:
            self.proc.wait(timeout=grace)
        except Exception:
            pass
        if self.exit_code() is None:
            self.kill_tree()
        self.alive = False
        self._close_pipes()


# -- 任务 ---------------------------------------------------------------

class Job(object):
    def __init__(self, job_id, params, session):
        self.id = job_id
        self.params = params
        self.session = session
        self.state = proto.ST_QUEUED
        self.created = time.time()
        self.started = 0.0
        self.finished = 0.0
        self.progress_done = 0
        self.progress_total = 0
        self.eta = None
        self.outputs = []
        self.warnings = []
        self.error = {}
        self.timing = {}
        self.note = ""
        self.cancel_requested = False
        self.hard_killed = False
        self.tmp_dir = ""
        self.done_event = threading.Event()
        self.cancel_timer = None

    def to_dict(self):
        total = self.progress_total
        return {
            "id": self.id,
            "state": self.state,
            "params": dict(self.params),
            "session": self.session,
            "client": self.params.get("client", ""),
            "project_id": self.params.get("project_id", ""),
            "progress": {
                "done": self.progress_done,
                "total": total,
                "percent": round(100.0 * self.progress_done / total, 1) if total else 0.0,
                "eta": self.eta,
            },
            "outputs": list(self.outputs),
            "warnings": list(self.warnings),
            "error": dict(self.error) if self.error else None,
            "timing": dict(self.timing),
            "note": self.note,
            "cancel_requested": self.cancel_requested,
            "hard_killed": self.hard_killed,
            "created": proto.iso_now(self.created),
            "started": proto.iso_now(self.started) if self.started else None,
            "finished": proto.iso_now(self.finished) if self.finished else None,
        }


# -- 服务核心 -----------------------------------------------------------

class Service(object):
    """协议处理 + 任务队列 + 模型常驻。不含 socket 监听（见 Server）。"""

    def __init__(self, cfg, logger):
        self.cfg = cfg
        self.log = logger
        self.token = cfg.token or proto.new_token()
        self.started = time.time()
        self.sessions = {}
        self.sessions_lock = threading.Lock()
        self.jobs = {}
        self.jobs_lock = threading.Lock()
        self.pending = collections.deque()
        self.queue_cv = threading.Condition()
        self.stopping = threading.Event()
        self.worker = None
        self.worker_lock = threading.RLock()
        self.op_lock = threading.Lock()
        self.busy_job = None
        self.last_used = 0.0
        self.env_info = {}
        self.threads = []
        self.waiters = {}            # job_id → [等待回包的登记项]
        self.waiters_lock = threading.Lock()

    # -- 生命周期 -------------------------------------------------------
    def start(self):
        self.sweep_inflight()          # 清掉上次被强杀留下的临时目录
        for target, name in ((self._run_loop, "job-runner"),
                             (self._janitor_loop, "janitor")):
            th = threading.Thread(target=target, name=name, daemon=True)
            th.start()
            self.threads.append(th)

    def stop(self):
        if self.stopping.is_set():
            return
        self.stopping.set()
        with self.queue_cv:
            self.queue_cv.notify_all()
        while self.pending:
            job = self.pending.popleft()
            self._finish(job, proto.ST_CANCELLED, note="服务关闭，排队中的任务未执行")
        job = self.busy_job
        if job is not None and not job.done_event.is_set():
            job.cancel_requested = True
            self.log.warn("stop_kill_running_job", job_id=job.id)
            with self.worker_lock:
                worker = self.worker
            if worker is not None:
                worker.kill_tree()
        self._unload_worker("shutdown", force=True)
        for th in self.threads:
            th.join(timeout=10)
        self._abort_waiters()

    def _abort_waiters(self):
        """停机时把还挂着的等待登记回成 pending，客户端不会一直等。"""
        with self.waiters_lock:
            entries = [e for lst in self.waiters.values() for e in lst]
            self.waiters.clear()
        for entry in entries:
            sess = entry["session"]
            if sess is None or sess.closed.is_set():
                continue
            sess.send(proto.make_response(entry["req_id"],
                                          {"job": entry["job"].to_dict(),
                                           "pending": True}))

    # -- 事件投递 ---------------------------------------------------------
    def broadcast(self, msg):
        """投递事件。

        带 ``job_id`` 的任务事件只投给该任务的 owner 会话（``Job.session``）；
        无任务归属的服务级事件（``job_id`` 为 None，如模型卸载日志）维持全播。
        应答不走这里，应答通道（respq）不受影响。
        """
        job_id = msg.get("job_id")
        if job_id:
            with self.jobs_lock:
                job = self.jobs.get(job_id)
            if job is not None:
                if job.session:
                    with self.sessions_lock:
                        sess = self.sessions.get(job.session)
                    if sess is not None:
                        sess.send(msg)
                return
        with self.sessions_lock:
            sessions = list(self.sessions.values())
        for sess in sessions:
            sess.send(msg)

    # -- 请求分发 -------------------------------------------------------
    def dispatch(self, op, params, session, req_id=None):
        if op == proto.OP_PING:
            return {"pong": True, "time": proto.iso_now(), "pid": os.getpid()}
        if op == proto.OP_MODELS:
            return {"models": catalog.describe(), "device": self.cfg.device,
                    "env": self.env_info}
        if op == proto.OP_SUBMIT:
            return self._submit(params, session)
        if op == proto.OP_STATUS:
            job_id = params.get("job_id")
            if job_id:
                job = self._get_job(job_id)
                self._authorize(job, session, "查询任务")
                return {"job": job.to_dict()}
            return self.status()
        if op == proto.OP_JOBS:
            return self._list_jobs(params)
        if op == proto.OP_CANCEL:
            return self._cancel(params.get("job_id"), session)
        if op == proto.OP_WAIT:
            return self.wait_job(params.get("job_id"), session,
                                 params.get("timeout"), req_id)
        if op == proto.OP_SHUTDOWN:
            # 只回执；真正的停机由连接线程在回包之后触发（见 Server._handle）。
            self.log.info("shutdown_requested", session=session.id,
                          client=session.client or None)
            return {"bye": True, "pid": os.getpid()}
        raise proto.ProtocolError(proto.ERR_UNKNOWN_OP, "未知操作：%r" % op,
                                  "支持：%s" % "、".join(proto.CLIENT_OPS))

    def status(self):
        with self.worker_lock:
            worker = self.worker
        loaded = (worker.loaded or {}) if worker else {}
        return {
            "pid": os.getpid(),
            "protocol": proto.PROTOCOL_VERSION,
            "started": proto.iso_now(self.started),
            "uptime": round(time.time() - self.started, 1),
            "device": self.cfg.device,
            "idle_timeout": self.cfg.idle_timeout,
            "cancel_grace": self.cfg.cancel_grace,
            "worker": {
                "running": bool(worker and worker.alive),
                "pid": worker.pid if worker else None,
                "model": loaded.get("model_id"),
                "device": loaded.get("device"),
                "sample_rate": loaded.get("sample_rate"),
                "busy": self.busy_job is not None,
                "idle_seconds": round(time.time() - self.last_used, 1)
                if self.last_used else None,
                "uptime": round(time.time() - worker.started, 1) if worker else None,
            },
            "queue": {
                "pending": [j.id for j in list(self.pending)],
                "running": self.busy_job.id if self.busy_job else None,
            },
            "jobs": len(self.jobs),
            "gpu": gpu_info(),
            "env": self.env_info,
        }

    def _list_jobs(self, params):
        project = params.get("project_id")
        limit = int(params.get("limit") or 50)
        with self.jobs_lock:
            jobs = list(self.jobs.values())
        if project:
            jobs = [j for j in jobs if j.params.get("project_id") == project]
        jobs.sort(key=lambda j: j.created, reverse=True)
        return {"jobs": [j.to_dict() for j in jobs[:limit]]}

    def _get_job(self, job_id):
        if not job_id:
            raise proto.ProtocolError(proto.ERR_BAD_PARAMS, "缺少 job_id")
        with self.jobs_lock:
            job = self.jobs.get(job_id)
        if job is None:
            raise proto.ProtocolError(proto.ERR_JOB_NOT_FOUND, "没有这个任务：%s" % job_id,
                                      "服务重启后旧任务号失效")
        return job

    def _authorize(self, job, session, action):
        """校验任务归属：只有提交该任务的会话能查询 / 等待 / 取消。

        归属字段复用既有的 ``Job.session``（提交时的会话号），不新增字段、不新增错误码，
        拒绝时复用 ``ERR_UNAUTHORIZED``。内部调用（``session`` 为 None，如服务端轮询）绕过。
        """
        if session is None or job.session == session.id:
            return
        raise proto.ProtocolError(
            proto.ERR_UNAUTHORIZED,
            "任务 %s 不属于当前会话，%s被拒绝" % (job.id, action),
            "只有提交该任务的会话可以%s；握手令牌只证明本机身份，不做跨会话归属" % action)

    def _submit(self, params, session):
        params = dict(params or {})
        params.setdefault("device", self.cfg.device)
        job_params = proto.normalize_job(params)      # 校验失败抛 ProtocolError
        # 技术防线 #5：不做静默 CPU 回退。子进程已经报过环境、且明确没有 CUDA 时，
        # 请求 device=cuda 直接拒绝，而不是等加载完再悄悄跑 CPU。
        # （env_info 还没探到时——服务刚起、第一个任务——只能等 _ensure_worker 里的复核，
        #   那里会把偏差记成 warning 并广播给客户端。）
        if job_params["device"] == "cuda" and self.env_info \
                and not self.env_info.get("cuda"):
            raise proto.ProtocolError(
                proto.ERR_DEVICE_UNAVAILABLE,
                "请求 device=cuda，但推理子进程报告本机没有可用的 CUDA",
                "不做静默 CPU 回退：改用 device=cpu，或修好 CUDA 后重启服务")
        missing = registry.check(job_params["model_id"])
        if missing:
            raise proto.ProtocolError(
                proto.ERR_MODEL_UNAVAILABLE,
                "模型不可用：" + "；".join(missing),
                "models.json 登记的是本机绝对路径，换机或挪动后要改这里")

        job = Job(proto.new_id("job"), job_params, session.id if session else "")
        with self.queue_cv:
            if len(self.pending) >= self.cfg.max_queue:
                raise proto.ProtocolError(
                    proto.ERR_QUEUE_FULL,
                    "排队已满（%d 个），稍后再提交" % self.cfg.max_queue)
            with self.jobs_lock:
                self.jobs[job.id] = job
            self.pending.append(job)
            position = len(self.pending)
            self.queue_cv.notify()
        self.log.info("job_submitted", job_id=job.id, model=job_params["model_id"],
                      client=job_params.get("client"), project=job_params.get("project_id"),
                      input=job_params["input"], out_dir=job_params["out_dir"],
                      position=position)
        self.broadcast(proto.make_event(proto.EV_STATE, job.id,
                                        {"state": job.state, "job": job.to_dict()}))
        return {"job_id": job.id, "state": job.state, "position": position,
                "job": job.to_dict()}

    def _cancel(self, job_id, session=None):
        job = self._get_job(job_id)
        # 鉴权先于任何状态改动：非 owner 不碰 cancel_requested、不起定时器；
        # 也先于终态判据，避免已收尾任务的归属信息被跨会话探到。
        self._authorize(job, session, "取消任务")
        if job.done_event.is_set():
            return {"job": job.to_dict(), "already_finished": True}
        # 审查 F15：排队中取消必须「锁内原子地判状态 + 移除」。
        # 执行线程 pop 之后、_set_state 之前，state 还是 queued——这时如果只看 state 就
        # 直接 _finish(CANCELLED)，执行线程随后会再 _finish(DONE)，任务状态被覆盖。
        # 所以：只有在同一个 queue_cv 临界区里真的把任务从 pending 里摘掉，才算排队中取消。
        dequeued = False
        with self.queue_cv:
            if job.state == proto.ST_QUEUED:
                try:
                    self.pending.remove(job)
                    dequeued = True
                except ValueError:
                    dequeued = False      # 已被执行线程取走 → 按运行中取消处理
        job.cancel_requested = True
        if dequeued:
            self.log.info("job_cancel_queued", job_id=job.id)
            self._finish(job, proto.ST_CANCELLED, note="排队中取消，未执行")
            return {"job": job.to_dict(), "cancelled": True}

        self.log.info("job_cancel_requested", job_id=job.id,
                      grace=self.cfg.cancel_grace)
        self._soft_cancel(job)
        timer = threading.Timer(self.cfg.cancel_grace, self._hard_cancel, args=(job,))
        timer.daemon = True
        job.cancel_timer = timer
        timer.start()
        self.broadcast(proto.make_event(proto.EV_STATE, job.id,
                                        {"state": job.state, "job": job.to_dict()}))
        return {"job": job.to_dict(), "cancel_requested": True,
                "grace": self.cfg.cancel_grace}

    def _soft_cancel(self, job):
        with self.worker_lock:
            worker = self.worker
        if worker is None:
            return
        try:
            worker.send({"op": "cancel", "job_id": job.id})
        except WorkerGone:
            pass

    def _hard_cancel(self, job):
        if job.done_event.is_set():
            return
        job.hard_killed = True
        self.log.warn("job_cancel_hard_kill", job_id=job.id,
                      note="软取消超期，杀掉推理子进程树")
        with self.worker_lock:
            worker = self.worker
        if worker is not None:
            worker.kill_tree()
        self.broadcast(proto.make_event(proto.EV_LOG, job.id,
                                        {"event": "hard_kill",
                                         "message": "软取消超期，已强制终止推理子进程"}))

    def wait_job(self, job_id, session=None, timeout=None, req_id=None):
        """等任务到终态。

        不能在连接线程里阻塞等待：同一条连接还要能发 cancel / status / ping。
        所以任务没结束时不立刻回包，而是登记等待；任务结束时由执行线程回包
        （见 _finish → _flush_waiters），超时由 janitor 回 pending。
        返回 DEFERRED 表示「应答已登记，稍后发出」。
        """
        job = self._get_job(job_id)
        self._authorize(job, session, "等待任务")
        if job.done_event.is_set():
            return {"job": job.to_dict(), "pending": False}
        if session is None or req_id is None:
            # 内部调用（没有可回包的会话）：退回轮询
            deadline = (time.time() + float(timeout)) if timeout else None
            while not job.done_event.is_set():
                if self.stopping.is_set():
                    break
                if deadline and time.time() > deadline:
                    return {"job": job.to_dict(), "pending": True}
                job.done_event.wait(0.25)
            return {"job": job.to_dict(), "pending": not job.done_event.is_set()}

        entry = {"session": session, "req_id": req_id, "job": job,
                 "deadline": (time.time() + float(timeout)) if timeout else None}
        with self.waiters_lock:
            self.waiters.setdefault(job.id, []).append(entry)
        self.log.info("job_wait_registered", job_id=job.id, session=session.id,
                      timeout=timeout)
        return DEFERRED

    def _flush_waiters(self, job):
        with self.waiters_lock:
            entries = self.waiters.pop(job.id, [])
        for entry in entries:
            sess = entry["session"]
            if sess is None or sess.closed.is_set():
                continue
            sess.send(proto.make_response(entry["req_id"],
                                          {"job": job.to_dict(), "pending": False}))

    def drop_waiters(self, session):
        """连接断开时清掉它登记的等待，避免任务结束后往死连接回包。"""
        with self.waiters_lock:
            for jid in list(self.waiters):
                keep = [e for e in self.waiters[jid] if e["session"] is not session]
                if keep:
                    self.waiters[jid] = keep
                else:
                    self.waiters.pop(jid, None)

    def _expire_waiters(self):
        now = time.time()
        expired = []
        with self.waiters_lock:
            for jid in list(self.waiters):
                keep = []
                for entry in self.waiters[jid]:
                    if entry["deadline"] and now > entry["deadline"]:
                        expired.append(entry)
                    else:
                        keep.append(entry)
                if keep:
                    self.waiters[jid] = keep
                else:
                    self.waiters.pop(jid, None)
        for entry in expired:
            sess = entry["session"]
            if sess is None or sess.closed.is_set():
                continue
            sess.send(proto.make_response(entry["req_id"],
                                          {"job": entry["job"].to_dict(),
                                           "pending": True}))

    # -- 队列执行 -------------------------------------------------------
    def _run_loop(self):
        while not self.stopping.is_set():
            with self.queue_cv:
                while not self.pending and not self.stopping.is_set():
                    self.queue_cv.wait(0.5)
                if self.stopping.is_set():
                    return
                job = self.pending.popleft()
            try:
                self._execute(job)
            except Exception as exc:      # 兜底：执行线程绝不能死
                self.log.error("runner_crash", job_id=job.id, error=str(exc),
                               traceback=traceback.format_exc())
                if not job.done_event.is_set():
                    self._finish(job, proto.ST_FAILED, error={
                        "code": proto.ERR_INTERNAL,
                        "message": "%s: %s" % (type(exc).__name__, exc)})

    def _execute(self, job):
        with self.worker_lock:
            self.busy_job = job
        job.started = time.time()
        self.last_used = job.started
        try:
            # 审查 F15：任务可能在排队→执行的窗口里已经被取消（cancel 拿不到 pending 里的它）。
            # 这里先看一眼，别白加载一次模型。
            if job.cancel_requested:
                self.log.info("job_cancel_before_start", job_id=job.id)
                self._finish(job, proto.ST_CANCELLED, note="已取消（开始执行前）")
                return
            self._set_state(job, proto.ST_LOADING)
            missing = registry.check(job.params["model_id"])
            if missing:
                self._finish(job, proto.ST_FAILED, error={
                    "code": proto.ERR_MODEL_UNAVAILABLE,
                    "message": "模型不可用：" + "；".join(missing),
                    "hint": "models.json 登记的是本机绝对路径"})
                return
            worker = self._ensure_worker(job.params["model_id"],
                                         job.params["device"], job)
            if worker is None:
                return

            self._set_state(job, proto.ST_RUNNING)
            out_dir = job.params["out_dir"]
            os.makedirs(out_dir, exist_ok=True)
            # 临时目录由 worker 在真正开始写文件时才建：任务在加载/推理阶段被强杀时，
            # 输出目录里不会留下一个空的 .stemdeck_tmp_*。同时登记到 inflight.json，
            # 万一服务在写文件途中被强杀，下次启动会把残留目录清掉。
            job.tmp_dir = os.path.join(out_dir, ".stemdeck_tmp_%s" % job.id)
            self._inflight_add(job.tmp_dir)
            worker.send({"op": "run", "job": {
                "job_id": job.id,
                "input": job.params["input"],
                "out_dir": out_dir,
                "tmp_dir": job.tmp_dir,
                "model_id": job.params["model_id"],
                "device": job.params["device"],
                "tracks": job.params["tracks"],
                "overwrite": job.params["overwrite"],
            }})
            self._pump_job(job, worker)
        except WorkerGone as exc:
            self._worker_gone(job, exc)
        except Exception as exc:
            self.log.error("job_exception", job_id=job.id, error=str(exc),
                           traceback=traceback.format_exc())
            self._finish(job, proto.ST_FAILED, error={
                "code": proto.ERR_INTERNAL,
                "message": "%s: %s" % (type(exc).__name__, exc),
                "traceback": traceback.format_exc()})
        finally:
            self._cancel_timer(job)
            with self.worker_lock:
                self.busy_job = None
            self.last_used = time.time()

    def _cancel_timer(self, job):
        if job.cancel_timer is not None:
            job.cancel_timer.cancel()
            job.cancel_timer = None

    def _set_state(self, job, state):
        with self.jobs_lock:
            job.state = state
        self.log.info("job_state", job_id=job.id, state=state)
        self.broadcast(proto.make_event(proto.EV_STATE, job.id, {"state": state}))

    def _finish(self, job, state, error=None, timing=None, note=""):
        """把任务收尾。**幂等**：同一个任务只收一次尾。

        审查 F15：取消线程与执行线程可能同时收尾（排队取消 vs 执行完、软取消 vs 硬杀）。
        这里在 jobs_lock 里「判 done_event + 写状态 + 置 done_event」一次做完，
        后到的 _finish 直接返回 False，不会把 cancelled 覆盖成 done。
        """
        with self.jobs_lock:
            if job.done_event.is_set():
                self.log.debug("job_finish_ignored", job_id=job.id, state=state)
                return False
            job.state = state
            job.finished = time.time()
            if error:
                job.error = error
            if timing:
                job.timing.update(timing)
            if note:
                job.note = note
            job.done_event.set()      # 锁内置位：别的线程拿到锁时一定看得见
        self._cancel_timer(job)
        self._cleanup_tmp(job)
        self.log.info("job_%s" % state, job_id=job.id,
                      model=job.params.get("model_id"),
                      client=job.params.get("client"),
                      seconds=round(job.finished - job.started, 2) if job.started else 0,
                      outputs=[o["name"] for o in job.outputs] or None,
                      error=(error or {}).get("message"), note=note or None)
        self.broadcast(proto.make_event(proto.EV_STATE, job.id,
                                        {"state": state, "job": job.to_dict()}))
        self._flush_waiters(job)
        return True

    def _cleanup_tmp(self, job):
        tmp_dir = job.tmp_dir
        if not tmp_dir:
            return
        if os.path.isdir(tmp_dir):
            shutil.rmtree(tmp_dir, ignore_errors=True)
        if os.path.isdir(tmp_dir):
            # 还没删干净（worker 还开着文件）：保留 inflight 登记，下次启动 sweep_inflight 清。
            self.log.warn("tmp_dir_not_removed", job_id=job.id, tmp_dir=tmp_dir)
        else:
            self._inflight_remove(tmp_dir)
        job.tmp_dir = ""

    # -- 临时目录登记（服务被强杀后不留半成品） ---------------------------
    def _inflight_path(self):
        return os.path.join(proto.runtime_dir(), "inflight.json")

    def _inflight_read(self):
        try:
            with open(self._inflight_path(), "r", encoding="utf-8") as fh:
                rows = json.load(fh)
        except (OSError, ValueError):
            return []
        return [r for r in rows if isinstance(r, dict)] if isinstance(rows, list) else []

    def _inflight_write(self, rows):
        path = self._inflight_path()
        try:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            tmp = path + ".tmp"
            with open(tmp, "w", encoding="utf-8") as fh:
                json.dump(rows, fh, ensure_ascii=False)
            os.replace(tmp, path)
        except OSError:
            pass          # 登记只是兜底，写不进去不影响任务

    def _inflight_add(self, tmp_dir):
        rows = [r for r in self._inflight_read() if r.get("tmp_dir") != tmp_dir]
        rows.append({"pid": os.getpid(), "tmp_dir": tmp_dir,
                     "at": proto.iso_now()})
        self._inflight_write(rows)

    def _inflight_remove(self, tmp_dir):
        rows = [r for r in self._inflight_read() if r.get("tmp_dir") != tmp_dir]
        self._inflight_write(rows)

    def sweep_inflight(self):
        """启动时清掉上一次被强杀留下的临时目录。

        只清「登记过的、且登记它的服务进程已经不在」的目录——别的服务还在用的不动。
        复审 N2：提交阶段被强杀时，``out_dir`` 里还会留下 ``.stemdeck_commit_*`` 暂存名
        和 ``.stemdeck_rollback_*`` 备份，它们不在登记里，按 job_id 单独扫一遍。
        """
        rows = self._inflight_read()
        removed = []
        keep = []
        leftovers = []
        for row in rows:
            tmp_dir = row.get("tmp_dir")
            pid = row.get("pid")
            if not tmp_dir or pid == os.getpid():
                continue
            if pid and proto.is_pid_alive(pid):
                keep.append(row)          # 另一个服务还在用，别动
                continue
            if os.path.isdir(tmp_dir):
                shutil.rmtree(tmp_dir, ignore_errors=True)
                removed.append(tmp_dir)
            leftovers.extend(self._sweep_commit_leftovers(tmp_dir))
        self._inflight_write(keep)
        if removed:
            self.log.warn("inflight_swept", removed=removed)
        if leftovers:
            self.log.warn("commit_leftovers_swept", touched=leftovers)
        return removed

    def _sweep_commit_leftovers(self, tmp_dir):
        """提交阶段被强杀后的残留：按回滚口径恢复，输出目录不留半成品。

        与 ``_rollback_commit`` 同一口径：
          * ``.stemdeck_commit_<job_id>_<n>`` 暂存名 → 删掉（这次提交没完成）；
          * ``<名字>.stemdeck_rollback_<job_id>`` 备份 → 还原成正式文件名
            （旧文件是被挪开的，不还原就等于把用户的旧产物弄丢了）。

        只动这个 job_id 名下的文件，别的任务（哪怕是活着的服务）不受影响。
        """
        out_dir = os.path.dirname(tmp_dir)
        name = os.path.basename(tmp_dir.rstrip(os.sep))
        prefix = ".stemdeck_tmp_"
        if not name.startswith(prefix) or not os.path.isdir(out_dir):
            return []
        job_id = name[len(prefix):]
        if not job_id:
            return []
        try:
            names = sorted(os.listdir(out_dir))
        except OSError:
            return []
        stage_prefix = ".stemdeck_commit_%s_" % job_id
        backup_suffix = ".stemdeck_rollback_%s" % job_id
        touched = []
        for entry in names:
            full = os.path.join(out_dir, entry)
            if entry.startswith(stage_prefix):
                try:
                    os.remove(full)
                    touched.append("stage_removed:%s" % entry)
                except OSError as exc:
                    self.log.warn("sweep_stage_cleanup_failed", path=full,
                                  error=str(exc))
            elif entry.endswith(backup_suffix):
                final = full[:-len(backup_suffix)]
                try:
                    os.replace(full, final)
                    touched.append("backup_restored:%s" % os.path.basename(final))
                except OSError as exc:
                    self.log.warn("sweep_backup_restore_failed", path=full,
                                  error=str(exc))
        return touched

    def _commit_outputs(self, job, ev):
        """把 worker 写好的产物转正。

        审查 F17（事务）与 F18（写盘阶段取消）：
          1. 先复查取消：写盘期间被取消就一个产物都不转正；
          2. 第一阶段：每个产物先改成 ``.stemdeck_commit_<job>_<n>`` 临时名
             —— 此时一个正式文件都没动；
          3. 第二阶段：全部改好名之后才统一转正；任何一个失败（或中途又被取消）
             就整体回滚：已转正的删掉/还原旧文件，剩下的临时名删掉。
        """
        if job.cancel_requested or job.done_event.is_set():
            self.log.info("commit_skipped_cancelled", job_id=job.id)
            self._finish(job, proto.ST_CANCELLED, note="已取消（输出未提交）")
            return
        out_dir = job.params["out_dir"]
        base = os.path.splitext(os.path.basename(job.params["input"]))[0]
        staged = []        # [(stage, final, item, name)]
        try:
            for item in ev.get("outputs", []):
                src = item.get("tmp")
                if not src or not os.path.isfile(src):
                    raise RuntimeError("子进程报告的输出文件不存在：%r" % src)
                name = item.get("name") or proto.final_name(
                    out_dir, base, item["key"], job.params["overwrite"])
                final = os.path.join(out_dir, name)
                # P4：目标已存在且是目录时，一律不挪、不覆盖（overwrite=true 也
                # 不例外）。目录不是产物文件，改名挪走等于把用户已有东西藏进
                # 输出目录；清理时又按「文件」判断，会被静默跳过留下残骸。
                if os.path.isdir(final):
                    raise RuntimeError(
                        "输出路径已被目录占用，不能覆盖或挪走已有目录：%s" % final)
                if os.path.exists(final) and not job.params["overwrite"]:
                    name = proto.final_name(out_dir, base, item["key"], False)
                    final = os.path.join(out_dir, name)
                    if os.path.isdir(final):
                        raise RuntimeError(
                            "输出路径已被目录占用，不能覆盖或挪走已有目录：%s"
                            % final)
                if any(row[1] == final for row in staged):
                    raise RuntimeError("两个轨道算出了同一个输出名：%s" % name)
                stage = os.path.join(out_dir, ".stemdeck_commit_%s_%d"
                                     % (job.id, len(staged)))
                os.replace(src, stage)     # 临时目录与 out_dir 同卷，改名是原子的
                staged.append((stage, final, item, name))
        except Exception:
            self._rollback_commit([], staged)
            raise

        promoted = []     # [(final, backup)]
        abort = None
        cancelled = False
        for stage, final, item, name in staged:
            if job.cancel_requested:
                cancelled = True
                break
            backup = ""
            try:
                if os.path.exists(final):
                    if os.path.isdir(final):
                        raise RuntimeError(
                            "输出路径已被目录占用，不能覆盖或挪走已有目录：%s"
                            % final)
                    if not job.params["overwrite"]:
                        raise RuntimeError("输出文件已存在且未允许覆盖：%s" % final)
                    # 允许覆盖：先把旧文件挪开，转正失败时还能还原
                    backup = final + ".stemdeck_rollback_%s" % job.id
                    os.replace(final, backup)
                os.replace(stage, final)
            except Exception as exc:
                abort = exc
                break
            promoted.append((final, backup))

        if cancelled or abort is not None:
            self._rollback_commit(promoted, staged)
            if cancelled:
                self.log.info("commit_aborted_cancelled", job_id=job.id)
                self._finish(job, proto.ST_CANCELLED, note="已取消（输出未提交）")
                return
            raise abort

        # 复审 N1：成功路径必须把备份删掉——否则输出目录里会永久残留一份旧版本
        # （`<名字>.stemdeck_rollback_<job_id>`），用户看到的是「成功覆盖了却多一个文件」。
        # 删不掉只记 warn：产物已经正确转正，不能因为清理失败把任务判成失败。
        for _final, backup in promoted:
            if not backup:
                continue
            try:
                if os.path.isfile(backup):
                    os.remove(backup)
                elif os.path.exists(backup):
                    # 备份不是普通文件（异常残留）：不能静默跳过，记 warn 留痕
                    self.log.warn("commit_backup_cleanup_unexpected_kind",
                                  job_id=job.id, backup=backup,
                                  kind=("dir" if os.path.isdir(backup)
                                        else "other"))
            except OSError as exc:
                self.log.warn("commit_backup_cleanup_failed", job_id=job.id,
                              backup=backup, error=str(exc))

        job.outputs = [{
            "key": item["key"], "name": name, "path": final,
            "seconds": item.get("seconds"), "peak": item.get("peak"),
            "sha256": item.get("sha256"),
        } for _stage, final, item, name in staged]
        self._finish(job, proto.ST_DONE, timing=ev.get("timing"))

    def _rollback_commit(self, promoted, staged):
        """回滚一次提交：已转正的还原/删除，剩下的临时名删掉，输出目录不留半成品。"""
        for final, backup in promoted:
            try:
                if backup and os.path.isfile(backup):
                    os.replace(backup, final)      # 还原被覆盖的旧文件
                elif os.path.isfile(final):
                    os.remove(final)
            except OSError as exc:
                self.log.warn("commit_rollback_failed", final=final, error=str(exc))
        for stage, _final, _item, _name in staged:
            try:
                if os.path.isfile(stage):
                    os.remove(stage)
            except OSError as exc:
                self.log.warn("commit_stage_cleanup_failed", stage=stage, error=str(exc))

    # -- 子进程管理 -----------------------------------------------------
    def _spawn_worker(self):
        argv = list(self.cfg.worker_argv or
                    [sys.executable, "-m", "stemdeck.worker"])
        env = dict(os.environ)
        src = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        env["PYTHONPATH"] = src + (os.pathsep + env["PYTHONPATH"]
                                   if env.get("PYTHONPATH") else "")
        env["PYTHONUNBUFFERED"] = "1"
        env.setdefault("STEMDECK_RUNTIME_DIR", proto.runtime_dir())
        worker = WorkerHandle(argv, env, self.log)
        try:
            self._wait_worker(worker, lambda m: m.get("event") == "ready",
                              self.cfg.spawn_timeout, "子进程启动")
            req_id = proto.new_id("info")
            worker.send({"op": "info", "id": req_id})
            ev = self._wait_worker(
                worker,
                lambda m: m.get("event") in ("info", "error") and m.get("req") == req_id,
                60.0, "环境信息")
            if ev.get("event") == "error":
                raise WorkerError(ev.get("message", "子进程环境探测失败"),
                                  ev.get("traceback"))
        except Exception:
            worker.dispose()        # 启动失败也不能留进程和管道
            raise
        self.env_info = ev.get("data") or {}
        self.log.info("worker_started", worker_pid=worker.pid, env=self.env_info)
        return worker

    def _wait_worker(self, worker, predicate, timeout, what):
        deadline = time.time() + timeout
        while True:
            remaining = deadline - time.time()
            if remaining <= 0:
                raise WorkerError("%s 超时（%.0f s）" % (what, timeout))
            ev = worker.next_event(timeout=min(0.5, remaining))
            if ev is None:
                if not worker.alive:
                    raise WorkerGone("%s 期间推理子进程退出（退出码 %s）"
                                     % (what, worker.exit_code()))
                continue
            if ev.get("event") == "_eof":
                raise WorkerGone("%s 期间推理子进程退出（退出码 %s）"
                                 % (what, worker.exit_code()))
            if predicate(ev):
                return ev
            self.log.debug("worker_event_ignored", event=ev.get("event"))

    def _ensure_worker(self, model_id, device, job):
        """保证有一个活着、且已加载 (model_id, device) 的子进程。失败时已把任务标为失败。"""
        key = (model_id, device)
        with self.op_lock:
            worker = self.worker
            if worker is not None and not worker.alive:
                self.log.warn("worker_dead_detected", worker_pid=worker.pid,
                              exit_code=worker.exit_code())
                self._drop_worker(worker)
                worker = None
            if worker is None:
                try:
                    worker = self._spawn_worker()
                except WorkerGone as exc:
                    self._fail_worker(job, exc)
                    return None
                except WorkerError as exc:
                    self._fail_worker(job, exc)
                    return None
                except Exception as exc:
                    self._fail_worker(job, exc)
                    return None
                self.worker = worker

            if worker.model_key != key:
                req_id = proto.new_id("load")
                t0 = time.time()
                try:
                    worker.send({"op": "load", "id": req_id, "model_id": model_id,
                                 "device": device})
                    ev = self._wait_worker(
                        worker,
                        lambda m: m.get("event") in ("loaded", "error")
                        and m.get("req") == req_id,
                        self.cfg.load_timeout, "加载模型 %s" % model_id)
                except WorkerGone as exc:
                    self._drop_worker(worker)
                    self._fail_worker(job, exc)
                    return None
                except WorkerError as exc:
                    self._fail_worker(job, exc)
                    return None
                if ev.get("event") == "error":
                    self._fail_worker(job, WorkerError(ev.get("message", "加载失败"),
                                                       ev.get("traceback")))
                    return None
                worker.model_key = key
                worker.loaded = {"model_id": model_id, "device": ev.get("device"),
                                 "sample_rate": ev.get("sample_rate")}
                self.log.info("model_loaded", job_id=job.id, model=model_id,
                              device=ev.get("device"), cached=ev.get("cached"),
                              seconds=round(time.time() - t0, 2))
                if device == "cuda" and ev.get("device") != "cuda":
                    # 技术防线 #5：偏差必须显式化——记进任务的 warnings、广播 warning 事件、
                    # 服务日志打 warn。客户端（CLI / 独立版 / 插件壳）必须把 warnings 打出来，
                    # 不允许「悄悄跑 CPU」。
                    job.warnings.append("请求 cuda，但实际在 %s 上推理" % ev.get("device"))
                    self.log.warn("device_mismatch", job_id=job.id, requested=device,
                                  actual=ev.get("device"), model=model_id)
                    self.broadcast(proto.make_event(
                        proto.EV_WARNING, job.id,
                        {"message": job.warnings[-1]}))
            else:
                # 模型常驻：worker 里已经是这个模型，直接跑，不重新加载（省掉加载时间与显存抖动）
                self.log.info("model_resident", job_id=job.id, model=model_id,
                              device=device,
                              sample_rate=(worker.loaded or {}).get("sample_rate"))
            return worker

    def _fail_worker(self, job, exc):
        detail = getattr(exc, "traceback_text", None)
        self.log.error("worker_failed", job_id=job.id, error=str(exc),
                       traceback=detail)
        if job.cancel_requested:
            self._finish(job, proto.ST_CANCELLED,
                         note="已强制终止推理子进程" if job.hard_killed else "已取消")
            return
        self._finish(job, proto.ST_FAILED, error={
            "code": proto.ERR_WORKER_DIED if isinstance(exc, WorkerGone)
            else proto.ERR_INTERNAL,
            "message": str(exc),
            "hint": "服务日志里有子进程 stderr；本机 cuFFT 在 CUDA 上会硬崩，"
                    "可先用 device=cpu 复现",
            "traceback": detail,
        })

    def _drop_worker(self, worker):
        with self.worker_lock:
            if self.worker is worker:
                self.worker = None
        worker.kill_tree()

    def _worker_gone(self, job, exc):
        with self.worker_lock:
            worker = self.worker
            if worker is not None and not worker.alive:
                self.worker = None
        code = worker.exit_code() if worker else None
        if worker is not None and not worker.alive:
            worker.dispose()        # 死了也要关管道，别留句柄
        self.log.error("worker_gone", job_id=job.id, exit_code=code, error=str(exc))
        if job.cancel_requested:
            self._finish(job, proto.ST_CANCELLED,
                         note="已强制终止推理子进程" if job.hard_killed else "已取消")
        else:
            self._finish(job, proto.ST_FAILED, error={
                "code": proto.ERR_WORKER_DIED,
                "message": "推理子进程异常退出（退出码 %s）：%s" % (code, exc),
                "hint": "本机 cuFFT 在 CUDA 上会硬崩（0xC0000005）；"
                        "先看服务日志里的 worker_stderr，再试 device=cpu 复现",
            })

    def _pump_job(self, job, worker):
        while True:
            ev = worker.next_event(timeout=0.5)
            if ev is None:
                if not worker.alive:
                    raise WorkerGone("推理子进程已退出（退出码 %s）"
                                     % worker.exit_code())
                continue
            etype = ev.get("event")
            if etype == "_eof":
                raise WorkerGone("推理子进程已退出（退出码 %s）" % worker.exit_code())
            if etype == "progress":
                self._on_progress(job, ev)
            elif etype == "stage":
                stage = ev.get("stage")
                if stage == "writing":
                    self._set_state(job, proto.ST_WRITING)
                else:
                    self.broadcast(proto.make_event(proto.EV_STAGE, job.id,
                                                    {"stage": stage}))
            elif etype == "input":
                job.timing["duration"] = ev.get("duration")
                job.timing["sample_rate"] = ev.get("sample_rate")
                self.broadcast(proto.make_event(proto.EV_STAGE, job.id, {
                    "stage": "separating", "duration": ev.get("duration"),
                    "sample_rate": ev.get("sample_rate")}))
            elif etype == "warning":
                job.warnings.append(ev.get("message", ""))
                self.broadcast(proto.make_event(proto.EV_WARNING, job.id,
                                                {"message": ev.get("message", "")}))
            elif etype == "result":
                self._commit_outputs(job, ev)
                return
            elif etype == "cancelled":
                self._finish(job, proto.ST_CANCELLED, note="已取消")
                return
            elif etype == "error":
                self._finish(job, proto.ST_FAILED, error={
                    "code": proto.ERR_INTERNAL,
                    "message": ev.get("message", "子进程报错"),
                    "traceback": ev.get("traceback"),
                    "hint": "完整栈在服务日志里",
                })
                return
            else:
                self.log.debug("worker_event_ignored", event=etype)

    def _on_progress(self, job, ev):
        done = int(ev.get("done") or 0)
        total = int(ev.get("total") or 0)
        with self.jobs_lock:
            job.progress_done, job.progress_total = done, total
            elapsed = time.time() - (job.started or job.created)
            job.eta = round(elapsed * (total - done) / done, 1) if done else None
            eta = job.eta
        self.broadcast(proto.make_event(proto.EV_PROGRESS, job.id, {
            "done": done, "total": total,
            "percent": round(100.0 * done / total, 1) if total else 0.0,
            "eta": eta}))

    # -- 空闲卸载 -------------------------------------------------------
    def _janitor_loop(self):
        while not self.stopping.wait(1.0):
            try:
                self._expire_waiters()
                self._maybe_unload()
            except Exception as exc:
                self.log.error("janitor_error", error=str(exc))

    def _maybe_unload(self):
        if self.cfg.idle_timeout <= 0:
            return
        with self.worker_lock:
            worker = self.worker
            if worker is None or self.busy_job is not None:
                return
            idle = time.time() - self.last_used
            if idle < self.cfg.idle_timeout:
                return
        # 审查 F16：把「刚才看到的那个 worker」一起传下去，_unload_worker 拿到 op_lock 之后
        # 要复查 busy_job 与 worker 身份，两样都对得上才真关。
        self._unload_worker("idle", idle_seconds=idle, expect_worker=worker)

    def _unload_worker(self, reason, idle_seconds=None, expect_worker=None, force=False):
        """关掉推理子进程（释放显存）。

        审查 F16：等 op_lock 的这段时间里可能已经来了新任务（执行线程在 _ensure_worker 里
        也要拿这把锁）。所以拿到锁之后必须复查：
          * busy_job 必须是空的 —— 有任务在跑/正在起 worker，绝不能关；
          * self.worker 必须还是 _maybe_unload 当时看到的那个 —— 换了就说明已经重建过了。
        任一条不满足就放弃卸载（force=True 的停机路径除外）。
        """
        if not self.op_lock.acquire(timeout=15):
            self.log.warn("unload_skipped_busy", reason=reason)
            return False
        try:
            with self.worker_lock:
                worker = self.worker
                if worker is None:
                    return False
                if not force:
                    if self.busy_job is not None:
                        self.log.info("unload_skipped_new_job", reason=reason,
                                      job_id=self.busy_job.id,
                                      worker_pid=worker.pid)
                        return False
                    if expect_worker is not None and worker is not expect_worker:
                        self.log.info("unload_skipped_worker_changed", reason=reason,
                                      worker_pid=worker.pid)
                        return False
                self.worker = None
            self.log.info("model_unload_begin", reason=reason, worker_pid=worker.pid,
                          idle_seconds=round(idle_seconds, 1) if idle_seconds else None)
            worker.close()
            gpu = gpu_info()
            self.log.info("model_unloaded", reason=reason, worker_pid=worker.pid,
                          gpu=gpu)
            self.broadcast(proto.make_event(proto.EV_LOG, None, {
                "event": "model_unloaded", "reason": reason, "gpu": gpu}))
            return True
        finally:
            self.op_lock.release()


# -- socket 服务 --------------------------------------------------------

class Server(object):
    def __init__(self, cfg=None, logger=None):
        self.cfg = cfg or ServeConfig()
        self.log = logger or JsonLogger(
            path=self.cfg.log_file or os.path.join(proto.runtime_dir(), "serve.log"),
            level=self.cfg.log_level)
        self.service = Service(self.cfg, self.log)
        self.sock = None
        self.port = None
        self._stop = threading.Event()
        # shutdown 请求只置这个标志；真正的停机由 serve_forever 的主线程做。
        # （早先把 stop() 丢进守护线程，主线程一返回解释器就退出，
        #   守护线程还没删 serve.json 就被干掉——服务「停了但发现文件还在」。）
        self._shutdown_requested = threading.Event()

    def start(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind((self.cfg.host, self.cfg.port))
        self.sock.listen(16)
        self.sock.settimeout(1.0)
        self.port = self.sock.getsockname()[1]
        self.service.start()
        info = {
            "version": proto.PROTOCOL_VERSION,
            "host": self.cfg.host,
            "port": self.port,
            "pid": os.getpid(),
            "token": self.service.token,
            "started": proto.iso_now(),
            "runtime_dir": proto.runtime_dir(),
        }
        path = proto.write_serve_info(info)
        self.log.info("serve_listening", host=self.cfg.host, port=self.port,
                      serve_file=path, device=self.cfg.device,
                      idle_timeout=self.cfg.idle_timeout,
                      cancel_grace=self.cfg.cancel_grace)
        return info

    def serve_forever(self):
        if self.sock is None:
            self.start()
        try:
            while not self._stop.is_set() and not self._shutdown_requested.is_set():
                try:
                    conn, addr = self.sock.accept()
                except socket.timeout:
                    continue
                except OSError:
                    break
                # 审查 F2：并发连接要有上限，否则一堆半开连接能把线程和内存占满。
                with self.service.sessions_lock:
                    live = len(self.service.sessions)
                if live >= self.cfg.max_sessions:
                    self.log.warn("reject_too_many_sessions", count=live,
                                  limit=self.cfg.max_sessions,
                                  peer=addr[0] if addr else "")
                    try:
                        conn.sendall(proto.encode(proto.make_error(
                            None, proto.ERR_TOO_MANY_SESSIONS,
                            "并发连接已达上限（%d），连接已关闭" % self.cfg.max_sessions,
                            "等服务上的任务结束或关掉多余客户端再重连")))
                    except OSError:
                        pass
                    try:
                        conn.close()
                    except OSError:
                        pass
                    continue
                threading.Thread(target=self._handle, args=(conn, addr),
                                 name="conn", daemon=True).start()
        finally:
            self.stop()

    def stop(self):
        if self._stop.is_set():
            return
        self._stop.set()
        try:
            if self.sock is not None:
                self.sock.close()
        except OSError:
            pass
        try:
            self.service.stop()
        finally:
            proto.remove_serve_info()
            self.log.info("serve_stopped")

    # -- 连接处理 -------------------------------------------------------
    def _handle(self, conn, addr):
        peer = addr[0] if addr else ""
        if not (peer.startswith("127.") or peer in ("::1", "localhost")):
            self.log.warn("reject_non_loopback", peer=peer)
            try:
                conn.close()
            except OSError:
                pass
            return

        sess = Session(proto.new_id("sess"), conn, addr, self.log)
        with self.service.sessions_lock:
            self.service.sessions[sess.id] = sess
        sess.start()
        self.log.info("conn_open", session=sess.id, peer=peer)
        reader = None
        try:
            # 审查 F2：握手限时。连上之后 handshake_timeout 秒内必须发 hello，
            # 否则回 unauthorized 并断开——不能让一条半开连接把读线程永久挂住。
            conn.settimeout(self.cfg.handshake_timeout)
            reader = conn.makefile("rb")
            while not sess.closed.is_set():
                try:
                    line = reader.readline(proto.MAX_LINE + 1)
                except socket.timeout:
                    if not sess.authed:
                        self.log.warn("handshake_timeout", session=sess.id, peer=peer,
                                      seconds=self.cfg.handshake_timeout)
                        sess.send(proto.make_error(
                            None, proto.ERR_UNAUTHORIZED,
                            "握手超时：连接后 %.0f s 内没有收到 hello"
                            % self.cfg.handshake_timeout,
                            "先读 %s 里的 token，再发 hello" % proto.serve_file()))
                    break
                if not line:
                    break
                if len(line) > proto.MAX_LINE:
                    sess.send(proto.make_error(None, proto.ERR_BAD_REQUEST,
                                               "单行超过 %d 字节上限" % proto.MAX_LINE))
                    break
                try:
                    req = proto.decode(line)
                    proto.check_version(req)
                except proto.ProtocolError as exc:
                    sess.send(proto.make_error(None, exc.code, exc.message, exc.hint))
                    continue

                req_id = req.get("id")
                op = req.get("op")
                if not sess.authed:
                    if not self._do_hello(sess, req, op):
                        break
                    conn.settimeout(None)     # 握手通过：之后按连接存活读，不再限时
                    continue
                if req.get("session") != sess.id:
                    sess.send(proto.make_error(
                        req_id, proto.ERR_UNAUTHORIZED, "会话号不符，连接已关闭",
                        "重新连接并握手"))
                    break
                try:
                    result = self.service.dispatch(op, req.get("params") or {},
                                                   sess, req_id)
                except proto.ProtocolError as exc:
                    sess.send(proto.make_error(req_id, exc.code, exc.message, exc.hint))
                    continue
                except Exception as exc:
                    self.log.error("dispatch_error", session=sess.id, op=op,
                                   error=str(exc), traceback=traceback.format_exc())
                    sess.send(proto.make_error(req_id, proto.ERR_INTERNAL,
                                               "%s: %s" % (type(exc).__name__, exc)))
                    continue
                if result is DEFERRED:
                    continue           # 应答稍后由执行线程 / janitor 发出
                sess.send(proto.make_response(req_id, result))
                if op == proto.OP_SHUTDOWN:
                    # 只请求停机：回包已经发出，主循环在 1 s 内退出并由主线程完整收尾
                    # （清队列、关 worker、删 serve.json、打 serve_stopped）。
                    self._shutdown_requested.set()
        except (OSError, ValueError):
            pass
        finally:
            if reader is not None:
                try:
                    reader.close()
                except Exception:
                    pass
            sess.close()
            self.service.drop_waiters(sess)
            with self.service.sessions_lock:
                self.service.sessions.pop(sess.id, None)
            self.log.info("conn_close", session=sess.id)

    def _do_hello(self, sess, req, op):
        """握手。成功返回 True；失败已回错误并要求断开连接。"""
        req_id = req.get("id")
        if op != proto.OP_HELLO:
            sess.send(proto.make_error(
                req_id, proto.ERR_UNAUTHORIZED, "尚未握手，第一条必须是 hello",
                "先读 %s 里的 token 再发 hello" % proto.serve_file()))
            return False
        params = req.get("params") or {}
        token = req.get("token") or params.get("token") or ""
        if not hmac.compare_digest(str(token).encode("utf-8"),
                                   self.service.token.encode("utf-8")):
            self.log.warn("hello_bad_token", session=sess.id)
            sess.send(proto.make_error(
                req_id, proto.ERR_UNAUTHORIZED, "令牌不正确，连接已关闭",
                "令牌在 %s；服务重启后会变，不做静默重试" % proto.serve_file()))
            return False
        sess.authed = True
        sess.client = str(params.get("client") or "")[:64]
        self.log.info("hello_ok", session=sess.id, client=sess.client or None)
        sess.send(proto.make_response(req_id, {
            "session": sess.id,
            "protocol": proto.PROTOCOL_VERSION,
            "pid": os.getpid(),
            "device": self.cfg.device,
            "idle_timeout": self.cfg.idle_timeout,
            "env": self.service.env_info,
        }))
        return True


# -- 入口 ---------------------------------------------------------------

def build_parser():
    p = argparse.ArgumentParser(prog="stemdeck serve", description="分轨台常驻服务")
    p.add_argument("--host", default=proto.DEFAULT_HOST, help="只监听回环地址")
    p.add_argument("--port", type=int, default=proto.DEFAULT_PORT,
                   help="0＝自动挑空闲端口（实际端口写进 serve.json）")
    p.add_argument("--device", default="cuda", choices=["cuda", "cpu"],
                   help="任务未指定 device 时的默认值")
    p.add_argument("--idle-timeout", type=float, default=proto.DEFAULT_IDLE_TIMEOUT,
                   help="空载多少秒后卸载模型（显存回落）；0＝不卸载")
    p.add_argument("--cancel-grace", type=float, default=proto.DEFAULT_CANCEL_GRACE,
                   help="软取消超期多少秒后硬杀推理子进程")
    p.add_argument("--max-sessions", type=int, default=16,
                   help="并发连接上限；超过的连接直接回 too_many_sessions 并关闭")
    p.add_argument("--handshake-timeout", type=float, default=10.0,
                   help="握手限时：连上之后多少秒内必须发 hello")
    p.add_argument("--log-file", default="",
                   help="结构化日志文件，默认 <运行期目录>/serve.log")
    p.add_argument("--log-level", default="info", choices=["debug", "info", "warn", "error"])
    return p


def main(argv=None):
    args = build_parser().parse_args(argv)
    cfg = ServeConfig(host=args.host, port=args.port, device=args.device,
                      idle_timeout=args.idle_timeout, cancel_grace=args.cancel_grace,
                      max_sessions=args.max_sessions,
                      handshake_timeout=args.handshake_timeout,
                      log_file=args.log_file, log_level=args.log_level)
    server = Server(cfg)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        server.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
