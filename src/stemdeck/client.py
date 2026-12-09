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


# 设计值与「判定余量」分开（测试报告低问题 9）：
# 实测 wait 30.013 s、status 30.001 s 正好压在 30 s 的设计边界上——服务端刚好在边界回包时，
# 客户端会把它误判成超时。所以判定用 timeout + grace，请求 deadline 与服务端 deadline
# 之间留出余量；wait 的服务端 deadline 始终比客户端早一个 grace。
DEFAULT_TIMEOUT = 30.0
DEFAULT_HEARTBEAT = 10.0
DEFAULT_CONNECT_TIMEOUT = 5.0
DEFAULT_GRACE = 5.0
DEFAULT_MAX_WAIT = 3600.0     # wait(timeout=None) 的兜底上限：服务假死也不会永久挂着


class Client(object):
    def __init__(self, host=None, port=None, token=None, client="python",
                 timeout=DEFAULT_TIMEOUT, heartbeat=DEFAULT_HEARTBEAT,
                 connect_timeout=DEFAULT_CONNECT_TIMEOUT, grace=DEFAULT_GRACE,
                 max_wait=DEFAULT_MAX_WAIT):
        self.host = host
        self.port = port
        self.token = token
        self.client_name = client
        self.timeout = timeout
        self.heartbeat = heartbeat
        self.connect_timeout = connect_timeout
        self.grace = grace
        self.max_wait = max_wait
        self.sock = None
        self.session = None
        self.server_info = {}
        self.on_progress = None
        self.on_state = None
        self.on_event = None
        self.on_warning = None
        self.warnings = []            # 收到的 warning 事件原文（技术防线 #5：不能悄悄吞掉）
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
        self._hb_sent_at = None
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
            elif ev == proto.EV_WARNING:
                # 审查 F42：warning 必须留痕，客户端不能悄悄吞掉（例如「请求 cuda 实际跑 cpu」）。
                text = data.get("message") or ""
                if text:
                    self.warnings.append(text)
                if self.on_warning:
                    self.on_warning(jid, data)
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
        """发一个请求并等它的应答；期间收到的事件转给回调。

        审查 F8：超时即关连接回错误——不留一条「服务端可能还在往里写」的半死连接，
        后续请求必须重新握手，不会把迟到的旧应答当成新应答。
        """
        if self.sock is None:
            self.connect()
        req_id = self._next_id()
        self._send(proto.make_request(op, params, req_id=req_id,
                                      session=self.session, token=token))
        limit = self.timeout if timeout is None else timeout
        deadline = time.time() + limit + self.grace if limit else float("inf")
        last_io = time.time()
        while True:
            line = self._read_line(deadline)
            if line is None:
                now = time.time()
                if now > deadline:
                    self.close()
                    raise ServeTimeout(
                        "等待服务应答超时（%.0f s + %.0f s 宽限）：%s"
                        % (limit, self.grace, op))
                idle = now - last_io
                if (self.heartbeat and idle >= self.heartbeat
                        and op != proto.OP_HELLO and self.session):
                    if self._hb_sent_at is None:
                        self._send(proto.make_request(
                            proto.OP_PING, {}, req_id=self._next_id(),
                            session=self.session))
                        self._hb_sent_at = now
                    elif now - self._hb_sent_at > self.heartbeat * 2 + self.grace:
                        # 心跳发出去之后两个周期（外加宽限）都没有任何数据回来：服务假死
                        waited = now - self._hb_sent_at
                        self.close()
                        raise ConnectionLost("服务无响应（心跳超时 %.0f s）" % waited)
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
            reply_id = reply.get("id")
            if reply.get("ok"):
                if reply_id != req_id:
                    continue          # 迟到/无法归属的成功应答：不是这个请求的
                return reply.get("result") or {}
            if reply_id is not None and reply_id != req_id:
                continue              # 别的请求的错误（比如心跳 ping），不归我们管
            # 复审 N3：id 为 None 的错误是服务端在「请求还没解析出来」时回的连接级错误
            # （单行超上限、JSON 解析失败、协议版本不匹配、握手超时）。不能当没看见——
            # 这个请求永远等不到应答，客户端会一直挂到超时。直接关连接并把错误抛出去。
            err = reply.get("error") or {}
            self.close()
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

    def wait(self, job_id, on_progress=None, on_state=None, on_warning=None,
             timeout=None):
        """等任务到终态。

        timeout=None 表示「一直等」，但不是无限期：服务端按 ``max_wait`` 登记等待到期，
        客户端的请求 deadline 再多一个 ``grace``。这样即使服务端的终态回包丢了
        （审查 F8），客户端也会拿到明确的 ServeTimeout 并关掉连接，而不是永久挂着。
        """
        if on_progress is not None:
            self.on_progress = on_progress
        if on_state is not None:
            self.on_state = on_state
        if on_warning is not None:
            self.on_warning = on_warning
        params = {"job_id": job_id}
        if timeout is not None:
            params["timeout"] = float(timeout)     # 让服务端也能按期清掉等待登记
            limit = float(timeout)
        else:
            params["timeout"] = float(self.max_wait)
            limit = float(self.max_wait)
        result = self.request(proto.OP_WAIT, params, timeout=limit)
        job = result.get("job") or {}
        if result.get("pending"):
            raise ServeTimeout("任务 %s 仍在进行，等待超时" % job_id)
        return job


def run_job(client="cli", on_progress=None, on_state=None, on_warning=None,
            timeout=None, **params):
    """连服务 → 提交 → 等完成 → 断开。返回任务字典（含 outputs 与 timing）。"""
    with Client(client=client) as cli:
        submitted = cli.submit(**params)
        job = cli.wait(submitted["job_id"], on_progress=on_progress,
                       on_state=on_state, on_warning=on_warning, timeout=timeout)
    return job
