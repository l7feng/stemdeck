# -*- coding: utf-8 -*-
"""分轨台服务协议（proto）：传输、消息信封、握手、任务参数与运行期发现文件。

传输：回环 TCP；一个连接内双向 JSON 行 —— 每行一个 UTF-8 JSON 对象，以 \\n 结尾。
音频永远不进消息：任务只传文件路径，结果只回文件路径与校验值（Plan S1 子任务④）。

三类消息：
  请求  {"v":1,"id":"<请求号>","op":"<操作>","session":"<会话号>","params":{...}}
  应答  {"v":1,"id":"<请求号>","ok":true,"result":{...}}
        {"v":1,"id":"<请求号>","ok":false,"error":{"code":"...","message":"...","hint":"..."}}
  事件  {"v":1,"event":"<事件名>","job_id":"<任务号>","data":{...}}

握手：连接后第一条必须是 hello，带上运行期发现文件（serve.json）里的令牌；
通过后服务端发会话号，之后每个请求都要带会话号。令牌不对直接拒绝并断开，
不做静默重试（Implement.md「技术防线」）。
"""
import ctypes
import json
import os
import secrets
import time

PROTOCOL_VERSION = 1
DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 0                 # 0＝由系统挑空闲端口，实际端口写进 serve.json
DEFAULT_IDLE_TIMEOUT = 600.0     # 空载 10 分钟卸载模型
DEFAULT_CANCEL_GRACE = 5.0       # 软取消超期后硬杀推理子进程
MAX_LINE = 1 << 20               # 单行上限 1 MiB；音频不走消息，用不到更大

# 客户端 → 服务端
OP_HELLO = "hello"
OP_PING = "ping"
OP_MODELS = "models"
OP_SUBMIT = "submit"
OP_WAIT = "wait"
OP_STATUS = "status"
OP_JOBS = "jobs"
OP_CANCEL = "cancel"
OP_SHUTDOWN = "shutdown"
CLIENT_OPS = (OP_HELLO, OP_PING, OP_MODELS, OP_SUBMIT, OP_WAIT, OP_STATUS,
              OP_JOBS, OP_CANCEL, OP_SHUTDOWN)

# 服务端 → 客户端（事件）
EV_STATE = "state"
EV_PROGRESS = "progress"
EV_STAGE = "stage"
EV_LOG = "log"
EV_WARNING = "warning"

# 错误码
ERR_BAD_REQUEST = "bad_request"
ERR_BAD_PARAMS = "bad_params"
ERR_UNAUTHORIZED = "unauthorized"
ERR_UNSUPPORTED_VERSION = "unsupported_version"
ERR_UNKNOWN_OP = "unknown_op"
ERR_MODEL_UNAVAILABLE = "model_unavailable"
ERR_JOB_NOT_FOUND = "job_not_found"
ERR_QUEUE_FULL = "queue_full"
ERR_WORKER_DIED = "worker_died"
ERR_DEVICE_UNAVAILABLE = "device_unavailable"
ERR_TOO_MANY_SESSIONS = "too_many_sessions"
ERR_INTERNAL = "internal"

# 任务状态
ST_QUEUED = "queued"
ST_LOADING = "loading"
ST_RUNNING = "running"
ST_WRITING = "writing"
ST_DONE = "done"
ST_FAILED = "failed"
ST_CANCELLED = "cancelled"
TERMINAL_STATES = (ST_DONE, ST_FAILED, ST_CANCELLED)


class ProtocolError(Exception):
    """协议层错误：带错误码与可复制的诊断提示。"""

    def __init__(self, code, message, hint=None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.hint = hint

    def to_dict(self):
        d = {"code": self.code, "message": self.message}
        if self.hint:
            d["hint"] = self.hint
        return d


# -- 消息信封 -----------------------------------------------------------

def encode(obj):
    """对象 → 一行字节（含换行）。"""
    return (json.dumps(obj, ensure_ascii=False, default=str) + "\n").encode("utf-8")


def decode(line):
    """一行字节/字符串 → 对象。失败抛 ProtocolError。"""
    if isinstance(line, (bytes, bytearray)):
        try:
            line = line.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ProtocolError(ERR_BAD_REQUEST, "消息不是 UTF-8：%s" % exc)
    line = line.strip()
    if not line:
        raise ProtocolError(ERR_BAD_REQUEST, "空消息")
    try:
        obj = json.loads(line)
    except ValueError as exc:
        raise ProtocolError(ERR_BAD_REQUEST, "消息不是合法 JSON：%s" % exc)
    if not isinstance(obj, dict):
        raise ProtocolError(ERR_BAD_REQUEST, "消息必须是 JSON 对象")
    return obj


def make_request(op, params=None, req_id=None, session=None, token=None):
    msg = {"v": PROTOCOL_VERSION, "id": req_id or new_id("req"), "op": op,
           "params": params or {}}
    if session:
        msg["session"] = session
    if token is not None:
        msg["token"] = token
    return msg


def make_response(req_id, result):
    return {"v": PROTOCOL_VERSION, "id": req_id, "ok": True, "result": result}


def make_error(req_id, code, message, hint=None):
    err = {"code": code, "message": message}
    if hint:
        err["hint"] = hint
    return {"v": PROTOCOL_VERSION, "id": req_id, "ok": False, "error": err}


def make_event(event, job_id=None, data=None):
    msg = {"v": PROTOCOL_VERSION, "event": event, "data": data or {}}
    if job_id:
        msg["job_id"] = job_id
    return msg


def check_version(msg):
    v = msg.get("v")
    if v != PROTOCOL_VERSION:
        raise ProtocolError(
            ERR_UNSUPPORTED_VERSION,
            "协议版本不匹配：客户端 %r，服务端 %d" % (v, PROTOCOL_VERSION),
            "升级到与服务端同版本的 stemdeck 客户端")


# -- 任务参数 -----------------------------------------------------------

def normalize_job(params):
    """校验并规范化提交参数。客户端与服务端共用，保证两处口径一致。

    失败一律抛 ProtocolError(ERR_BAD_PARAMS)，不做静默修正。
    """
    if not isinstance(params, dict):
        raise ProtocolError(ERR_BAD_PARAMS, "params 必须是对象")

    from . import catalog, registry

    raw = params.get("input")
    if not raw or not isinstance(raw, str):
        raise ProtocolError(ERR_BAD_PARAMS, "缺少 input（输入音频路径）")
    inp = os.path.abspath(raw)
    if not os.path.isfile(inp):
        raise ProtocolError(ERR_BAD_PARAMS, "输入文件不存在：%s" % inp)

    out_dir = params.get("out_dir") or os.path.join(os.path.dirname(inp), "stemdeck_out")
    if not isinstance(out_dir, str):
        raise ProtocolError(ERR_BAD_PARAMS, "out_dir 必须是字符串")
    out_dir = os.path.abspath(out_dir)

    model_id = params.get("model_id")
    engine = params.get("engine")
    if not model_id and not engine:
        raise ProtocolError(ERR_BAD_PARAMS, "需要 model_id 或 engine")
    try:
        model_id = catalog.resolve(model_id=model_id, engine=engine)
    except KeyError as exc:
        raise ProtocolError(ERR_BAD_PARAMS, str(exc))

    entry = registry.models().get(model_id)
    if not entry:
        raise ProtocolError(ERR_BAD_PARAMS, "未登记模型：%s" % model_id,
                            "用 `stemdeck list` 看已登记的模型 id")

    tracks = params.get("tracks")
    if tracks is not None:
        if isinstance(tracks, str):
            tracks = [s.strip() for s in tracks.split(",") if s.strip()]
        if not isinstance(tracks, (list, tuple)):
            raise ProtocolError(ERR_BAD_PARAMS, "tracks 必须是数组或逗号分隔字符串")
        tracks = [str(t).strip().lower() for t in tracks if str(t).strip()]
        if not tracks:
            tracks = None
        else:
            known = [str(k).lower() for k in entry.get("tracks", [])]
            unknown = [t for t in tracks if t not in known]
            if unknown:
                raise ProtocolError(
                    ERR_BAD_PARAMS,
                    "模型 %s 没有轨道 %s（可用：%s）" % (model_id, "、".join(unknown),
                                                "、".join(known)),
                    "轨道用内部 key（全小写），不是界面上的中文名")

    device = params.get("device") or "cuda"
    if device not in ("cuda", "cpu"):
        raise ProtocolError(ERR_BAD_PARAMS, "device 只能是 cuda 或 cpu，收到 %r" % device)

    def _text(name, default=""):
        val = params.get(name)
        if val is None:
            return default
        if not isinstance(val, str):
            raise ProtocolError(ERR_BAD_PARAMS, "%s 必须是字符串" % name)
        return val[:64]

    return {
        "input": inp,
        "out_dir": out_dir,
        "model_id": model_id,
        "engine": entry.get("engine", ""),
        "tracks": tracks,
        "device": device,
        "overwrite": bool(params.get("overwrite", False)),
        "client": _text("client", "unknown"),
        "project_id": _text("project_id", ""),
        "label": _text("label", ""),
    }


# -- 输出命名 -----------------------------------------------------------

def final_name(out_dir, base, key, overwrite=False):
    """轨道输出文件名：`<输入名>_<轨道key>.wav`（key 全小写）。

    不覆盖时沿用 audio.save_wav 的规则自动加 _1、_2 后缀；服务端与推理子进程
    共用这一个函数，保证「经服务」与「直接调 CLI」的文件名一致。
    """
    name = "%s_%s.wav" % (base, key)
    if overwrite:
        return name
    if not os.path.exists(os.path.join(out_dir, name)):
        return name
    i = 1
    while os.path.exists(os.path.join(out_dir, "%s_%s_%d.wav" % (base, key, i))):
        i += 1
    return "%s_%s_%d.wav" % (base, key, i)


# -- 运行期发现文件 -----------------------------------------------------

def runtime_dir():
    """运行期目录：serve.json 与默认日志落点。环境变量可覆盖（测试用）。"""
    env = os.environ.get("STEMDECK_RUNTIME_DIR")
    if env:
        return os.path.abspath(env)
    # 统一到软件数据根；D: 不可用时退回用户本地应用数据目录。
    if os.name == "nt" and os.path.isdir("D:\\"):
        return os.path.join("D:\\", "Apps", "stemdeck", "data")
    if os.name == "nt":
        base = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
        return os.path.join(base, "StemDeck")
    return os.path.join(os.path.expanduser("~"), ".stemdeck")


def serve_file():
    return os.path.join(runtime_dir(), "serve.json")


def _restrict(path):
    """尽量把文件权限收到当前用户（Windows 用 icacls，失败不影响功能）。"""
    try:
        if os.name == "nt":
            user = os.environ.get("USERNAME", "")
            if not user:
                return
            import subprocess
            subprocess.run(["icacls", path, "/inheritance:r", "/grant:r", "%s:F" % user],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                           creationflags=0x08000000)
        else:
            os.chmod(path, 0o600)
    except Exception:
        pass


def write_serve_info(info):
    path = serve_file()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "wb") as fh:
        fh.write(encode(info))
    _restrict(tmp)
    os.replace(tmp, path)
    return path


def read_serve_info():
    """读 serve.json；不存在或损坏返回 None。"""
    path = serve_file()
    if not os.path.isfile(path):
        return None
    try:
        with open(path, "rb") as fh:
            return decode(fh.read())
    except (ProtocolError, OSError):
        return None


def remove_serve_info():
    try:
        os.remove(serve_file())
    except OSError:
        pass


def is_pid_alive(pid):
    """进程是否还活着。Windows 上不能用 os.kill(pid, 0)（会真的杀进程）。"""
    try:
        pid = int(pid)
    except (TypeError, ValueError):
        return False
    if pid <= 0:
        return False
    if os.name == "nt":
        k32 = ctypes.windll.kernel32
        k32.OpenProcess.restype = ctypes.c_void_p
        k32.OpenProcess.argtypes = [ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong]
        k32.GetExitCodeProcess.argtypes = [ctypes.c_void_p,
                                           ctypes.POINTER(ctypes.c_ulong)]
        k32.CloseHandle.argtypes = [ctypes.c_void_p]
        handle = k32.OpenProcess(0x1000, False, pid)   # PROCESS_QUERY_LIMITED_INFORMATION
        if not handle:
            return False
        try:
            code = ctypes.c_ulong()
            if not k32.GetExitCodeProcess(handle, ctypes.byref(code)):
                return False
            return code.value == 259                   # STILL_ACTIVE
        finally:
            k32.CloseHandle(handle)
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def new_token():
    return secrets.token_urlsafe(32)


def new_id(prefix):
    return "%s-%s" % (prefix, secrets.token_hex(6))


def iso_now(ts=None):
    import datetime
    ts = time.time() if ts is None else ts
    return datetime.datetime.fromtimestamp(ts).astimezone().isoformat(
        timespec="milliseconds")
