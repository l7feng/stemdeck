# -*- coding: utf-8 -*-
"""纯 Python 客户端：命令行、独立版与将来的插件壳都照这套协议走。

    from stemdeck.client import Client
    with Client(client="cli") as c:
        job = c.submit(input="a.wav", engine="bandit", out_dir="out")
        result = c.wait(job["job_id"], on_progress=lambda jid, d: print(d["percent"]))
        print(result["outputs"])

纪律（对应验收「杀掉服务后客户端给明确错误、不静默重试、不卡死」）：
  * 连不上、连接被断、服务无响应，一律抛 ServeUnavailable / ConnectionLost，
    带上可复制的诊断命令，绝不自动重连或重试；
  * 等待期间发心跳，服务假死能及时发现，不会无限挂着。
"""
import select
import socket
import time

from . import proto

_DIAG = ("诊断：先看 %s 里的 serve.json 是否存在；"
         "再运行 `python -m stemdeck.cli status`；"
         "服务未启动时用 `python -m stemdeck.cli serve` 起服务。" % proto.serve_file())


class ServeError(RuntimeError):
    def __init__(self, code, message, hint=None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.hint = hint

    def __str__(self):
        text = "%s［%s］" % (self.message, self.code)
        return "%s\n%s" % (text, self.hint) if self.hint else text


class ServeUnavailable(ServeError):
    def __init__(self, message, hint=None):
        super().__init__("serve_unavailable", message, hint or _DIAG)


class ConnectionLost(ServeError):
    def __init__(self, message, hint=None):
        super().__init__("connection_lost", message,
                         hint or ("服务可能被杀或崩溃；不做静默重试。"
                                  "确认服务状态后重新提交任务。\n" + _DIAG))


class ServeTimeout(ServeError):
    def __init__(self, message, hint=None):
        super().__init__("timeout", message, hint)


class Client(object):
    def __init__(self, host=None, port=None, token=None, client="python",
                 timeout=30.0, heartbeat=10.0, connect_timeout=5.0):
        self.host = host
        self.port = port
        self.token = token
        self.client_name = client
        self.timeout = timeout
        self.heartbeat = heartbeat
        self.connect_timeout = connect_timeout
        self.sock = None
        self.session = None
        self.server_info = {}
        self.on_progress = None
        self.on_state = None
        self.on_event = None
        self.last_callback_error = None
        self._buf = b""
        self._hb_sent_at = None
        self._seq = 0

    # -- 连接 -----------------------------------------------------------
    def connect(self):
        if self.sock is not None:
            return self.server_info
        info = None
        if self.host is None or self.port is None or self.token is None:
            info = proto.read_serve_info()
        host = self.host or (info or {}).get("host")
        port = self.port or (info or {}).get("port")
        token = self.token or (info or {}).get("token")
        if not host or not port or not token:
            raise ServeUnavailable(
                "分轨台服务未启动：找不到可用的 %s" % proto.serve_file())
        if info and info.get("pid") and not proto.is_pid_alive(info["pid"]):
            raise ServeUnavailable(
                "serve.json 是旧的：服务进程 %s 已不在运行" % info.get("pid"))
        try:
            self.sock = socket.create_connection((host, int(port)),
                                                 timeout=self.connect_timeout)
        except OSError as exc:
            raise ServeUnavailable("连不上分轨台服务 %s:%s（%s）" % (host, port, exc))
        self.sock.settimeout(None)
        self._buf = b""
        result = self.request(proto.OP_HELLO, {"client": self.client_name},
                              token=token, timeout=self.connect_timeout)
        self.session = result.get("session")
        self.server_info = result
        return result

    def close(self):
        if self.sock is None:
            return
        try:
            self.sock.close()
        except OSError:
            pass
        self.sock = None
        self._buf = b""
        self.session = None

    def __enter__(self):
        self.connect()
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()
        return False

    # -- 收发 -----------------------------------------------------------
    def _send(self, msg):
        if self.sock is None:
            raise ServeUnavailable("尚未连接服务")
        try:
            self.sock.sendall(proto.encode(msg))
        except OSError as exc:
            raise ConnectionLost("发送失败，服务连接已断：%s" % exc)

    def _next_id(self):
        self._seq += 1
        return "c%d-%s" % (self._seq, proto.new_id("r"))

    def _emit_event(self, msg):
        ev = msg.get("event")
        data = msg.get("data") or {}
        jid = msg.get("job_id")
        try:
            if ev == proto.EV_PROGRESS and self.on_progress:
                self.on_progress(jid, data)
            elif ev == proto.EV_STATE and self.on_state:
                self.on_state(jid, data)
            if self.on_event:
                self.on_event(msg)
        except Exception as exc:      # 回调出错不能破坏协议循环
            self.last_callback_error = exc

    def _read_line(self, deadline):
        """读一整行。

        用 select 等可读，不给 socket 设超时：socket.makefile() 遇超时后缓冲区就废了，
        后续读会抛 "cannot read from timed out object"。没有数据时返回 None，
        由调用方决定是否发心跳。
        """
        while True:
            nl = self._buf.find(b"\n")
            if nl >= 0:
                line, self._buf = self._buf[:nl], self._buf[nl + 1:]
                return line
            if len(self._buf) > proto.MAX_LINE * 2:
                raise ServeError(proto.ERR_BAD_REQUEST,
                                 "服务发来的单行超过上限（%d 字节）" % proto.MAX_LINE)
            now = time.time()
            if now > deadline:
                return None
            wait = 1.0 if deadline == float("inf") else min(1.0, deadline - now)
            ready, _, _ = select.select([self.sock], [], [], max(0.05, wait))
            if not ready:
                return None
            try:
                chunk = self.sock.recv(65536)
            except OSError as exc:
                raise ConnectionLost("读服务应答失败：%s" % exc)
            if not chunk:
                raise ConnectionLost("服务已断开连接（进程可能被杀掉或崩溃）")
            self._buf += chunk

    def request(self, op, params=None, token=None, timeout=None):
        """发一个请求并等它的应答；期间收到的事件转给回调。"""
        if self.sock is None:
            self.connect()
        req_id = self._next_id()
        self._send(proto.make_request(op, params, req_id=req_id,
                                      session=self.session, token=token))
        limit = self.timeout if timeout is None else timeout
        deadline = time.time() + limit if limit else float("inf")
        last_io = time.time()
        while True:
            line = self._read_line(deadline)
            if line is None:
                if time.time() > deadline:
                    raise ServeTimeout("等待服务应答超时（%.0f s）：%s" % (limit, op))
                idle = time.time() - last_io
                if (self.heartbeat and idle >= self.heartbeat
                        and op != proto.OP_HELLO and self.session):
                    if (self._hb_sent_at
                            and time.time() - self._hb_sent_at > self.heartbeat * 2):
                        raise ConnectionLost("服务无响应（心跳超时 %.0f s）" % idle)
                    if not self._hb_sent_at:
                        self._send(proto.make_request(
                            proto.OP_PING, {}, req_id=self._next_id(),
                            session=self.session))
                        self._hb_sent_at = time.time()
                continue
            last_io = time.time()
            self._hb_sent_at = None
            try:
                reply = proto.decode(line)
            except proto.ProtocolError:
                continue
            if reply.get("event"):
                self._emit_event(reply)
                continue
            if reply.get("id") != req_id:
                continue
            if reply.get("ok"):
                return reply.get("result") or {}
            err = reply.get("error") or {}
            raise ServeError(err.get("code", "error"),
                             err.get("message", "服务返回未知错误"),
                             err.get("hint"))

    # -- 业务接口 -------------------------------------------------------
    def ping(self):
        return self.request(proto.OP_PING)

    def models(self):
        return self.request(proto.OP_MODELS)

    def submit(self, **params):
        params.setdefault("client", self.client_name)
        return self.request(proto.OP_SUBMIT, params)

    def status(self, job_id=None):
        return self.request(proto.OP_STATUS, {"job_id": job_id} if job_id else {})

    def jobs(self, project_id=None, limit=50):
        params = {"limit": limit}
        if project_id:
            params["project_id"] = project_id
        return self.request(proto.OP_JOBS, params)

    def cancel(self, job_id):
        return self.request(proto.OP_CANCEL, {"job_id": job_id})

    def shutdown(self):
        return self.request(proto.OP_SHUTDOWN, timeout=5.0)

    def wait(self, job_id, on_progress=None, on_state=None, timeout=None):
        """等任务到终态。

        timeout=None 表示一直等：长任务（加载模型 + 推理）可能跑几分钟，
        不能套用单次请求的 self.timeout；服务假死靠心跳 ping 发现。
        """
        if on_progress is not None:
            self.on_progress = on_progress
        if on_state is not None:
            self.on_state = on_state
        params = {"job_id": job_id}
        if timeout is not None:
            params["timeout"] = float(timeout)     # 让服务端也能按期清掉等待登记
        limit = float("inf") if timeout is None else timeout
        result = self.request(proto.OP_WAIT, params, timeout=limit)
        job = result.get("job") or {}
        if result.get("pending"):
            raise ServeTimeout("任务 %s 仍在进行，等待超时" % job_id)
        return job


def run_job(client="cli", on_progress=None, on_state=None, timeout=None, **params):
    """连服务 → 提交 → 等完成 → 断开。返回任务字典（含 outputs 与 timing）。"""
    with Client(client=client) as cli:
        submitted = cli.submit(**params)
        job = cli.wait(submitted["job_id"], on_progress=on_progress,
                       on_state=on_state, timeout=timeout)
    return job
