# -*- coding: utf-8 -*-
"""服务层单测（不加载 torch、不碰权重）：协议、握手、队列、取消、空闲卸载、进程被杀。

    python -m unittest discover -s tests -v

推理子进程用一个桩（stub_worker）顶替：它按同一套 JSON 行协议说话，
可以按输入文件名切换「正常 / 慢 / 挂住 / 崩溃 / 报错」五种行为。
"""
import io
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

SRC = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "src"))
if SRC not in sys.path:
    sys.path.insert(0, SRC)

from stemdeck import client as client_mod  # noqa: E402
from stemdeck import proto, serve  # noqa: E402

STUB_WORKER = '''# -*- coding: utf-8 -*-
"""测试用推理子进程桩：同一套 JSON 行协议，不碰 torch。"""
import hashlib
import json
import os
import queue
import sys
import threading
import time

from stemdeck import proto

CANCEL = threading.Event()
CURRENT = [None]
Q = queue.Queue()


def emit(obj):
    # 与真实 worker 一致：协议行走 UTF-8 字节，不依赖平台默认编码
    sys.stdout.buffer.write(
        json.dumps(obj, ensure_ascii=False).encode("utf-8") + b"\\n")
    sys.stdout.buffer.flush()


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        h.update(fh.read())
    return h.hexdigest()


def reader():
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
        except ValueError:
            continue
        if msg.get("op") == "cancel":
            if CURRENT[0] is not None and msg.get("job_id") in (None, CURRENT[0]):
                CANCEL.set()
            continue
        Q.put(msg)
    Q.put(None)


def run_job(msg):
    job = msg["job"]
    jid = job["job_id"]
    CURRENT[0] = jid
    CANCEL.clear()
    name = os.path.basename(job["input"]).lower()
    tmp = job["tmp_dir"]
    os.makedirs(tmp, exist_ok=True)
    base = os.path.splitext(os.path.basename(job["input"]))[0]

    emit({"event": "stage", "job_id": jid, "stage": "decoding"})
    emit({"event": "input", "job_id": jid, "duration": 1.0,
          "sample_rate": 48000, "source_rate": 48000})

    if "crash" in name:
        os._exit(3)
    if "error" in name:
        emit({"event": "error", "job_id": jid, "message": "stub: 故意报错",
              "traceback": "stub traceback"})
        return
    if "hang" in name:
        while True:            # 不看 CANCEL，等服务端硬杀
            time.sleep(0.2)

    total = 4
    slow = "slow" in name
    emit({"event": "stage", "job_id": jid, "stage": "separating"})
    for i in range(1, total + 1):
        time.sleep(0.6 if slow else 0.05)
        if CANCEL.is_set():
            emit({"event": "cancelled", "job_id": jid})
            return
        emit({"event": "progress", "job_id": jid, "done": i, "total": total})

    emit({"event": "stage", "job_id": jid, "stage": "writing"})
    outputs = []
    for key in ("speech", "music"):
        out_name = proto.final_name(job["out_dir"], base, key,
                                    job.get("overwrite", False))
        path = os.path.join(tmp, out_name)
        with open(path, "wb") as fh:
            fh.write(("stub-%s-%s" % (jid, key)).encode("utf-8"))
        outputs.append({"key": key, "name": out_name, "tmp": path,
                        "seconds": 1.0, "peak": 0.5, "sha256": sha256(path)})
    emit({"event": "result", "job_id": jid, "outputs": outputs,
          "timing": {"separate": 0.2, "write": 0.01, "total": 0.3,
                     "duration": 1.0, "realtime": 5.0}})


def main():
    emit({"event": "ready", "pid": os.getpid()})
    threading.Thread(target=reader, daemon=True).start()
    while True:
        msg = Q.get()
        if msg is None or msg.get("op") == "shutdown":
            emit({"event": "bye"})
            break
        op = msg.get("op")
        if op == "info":
            emit({"event": "info", "req": msg.get("id"),
                  "data": {"pid": os.getpid(), "torch": "stub", "cuda": False,
                           "gpu": "", "fftfix": True}})
        elif op == "load":
            if os.environ.get("STUB_LOAD_FAIL") == "1":
                emit({"event": "error", "req": msg.get("id"),
                      "message": "stub: 权重不存在"})
                continue
            # STUB_DEVICE 用来模拟「请求 cuda、实际跑 cpu」（审查 F42）
            device = os.environ.get("STUB_DEVICE") or msg.get("device")
            emit({"event": "loaded", "req": msg.get("id"),
                  "model_id": msg["model_id"], "device": device,
                  "sample_rate": 48000, "seconds": 0.01, "cached": False})
        elif op == "run":
            try:
                run_job(msg)
            finally:
                CURRENT[0] = None
        else:
            emit({"event": "error", "req": msg.get("id"),
                  "message": "stub: 未知指令 %r" % op})


main()
'''

SERVER_SCRIPT = '''# -*- coding: utf-8 -*-
import sys

sys.path.insert(0, {src!r})

from stemdeck import serve

cfg = serve.ServeConfig(port=0, device="cpu", idle_timeout=0.0,
                        cancel_grace=30.0, log_file={log!r},
                        worker_argv=[sys.executable, {stub!r}])
serve.Server(cfg).serve_forever()
'''


def kill_tree(pid):
    if os.name == "nt":
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(pid)],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       creationflags=0x08000000)
    else:
        import signal
        try:
            os.killpg(os.getpgid(pid), signal.SIGKILL)
        except Exception:
            pass


def sha256_file(path):
    import hashlib
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        h.update(fh.read())
    return h.hexdigest()


class ServeTestCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="stemdeck-serve-test-")
        self._old_runtime = os.environ.get("STEMDECK_RUNTIME_DIR")
        os.environ["STEMDECK_RUNTIME_DIR"] = os.path.join(self.tmp, "runtime")
        self.stub = os.path.join(self.tmp, "stub_worker.py")
        with open(self.stub, "w", encoding="utf-8") as fh:
            fh.write(STUB_WORKER)
        self.out_dir = os.path.join(self.tmp, "out")
        self.inputs = {}
        for name in ("ok.wav", "slow.wav", "hang.wav", "crash.wav", "error.wav"):
            path = os.path.join(self.tmp, name)
            with open(path, "wb") as fh:
                fh.write(b"RIFFstub")
            self.inputs[name] = path
        self.server = None
        self.clients = []

    def tearDown(self):
        for cli in self.clients:
            cli.close()
        if self.server is not None:
            try:
                self.server.stop()
            except Exception:
                pass
            self.server = None
        if self._old_runtime is None:
            os.environ.pop("STEMDECK_RUNTIME_DIR", None)
        else:
            os.environ["STEMDECK_RUNTIME_DIR"] = self._old_runtime
        shutil.rmtree(self.tmp, ignore_errors=True)

    def start_server(self, **overrides):
        kwargs = dict(port=0, device="cpu", idle_timeout=0.0, cancel_grace=0.5,
                      log_file=os.path.join(self.tmp, "serve.log"),
                      worker_argv=[sys.executable, self.stub])
        kwargs.update(overrides)
        self.server = serve.Server(serve.ServeConfig(**kwargs))
        info = self.server.start()
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        return info

    def client(self, **kwargs):
        cli = client_mod.Client(client="test", **kwargs)
        cli.connect()
        self.clients.append(cli)
        return cli

    def submit(self, cli, name, **params):
        params.setdefault("out_dir", self.out_dir)
        params.setdefault("model_id", "bandit_multi")
        params.setdefault("device", "cpu")
        return cli.submit(input=self.inputs[name], **params)

    def out_files(self):
        if not os.path.isdir(self.out_dir):
            return []
        return sorted(os.listdir(self.out_dir))

    def _wait_busy(self, cli, timeout=30):
        """等任务真正进入运行态（子进程已起来），返回子进程 pid。"""
        deadline = time.time() + timeout
        while time.time() < deadline:
            worker = cli.status()["worker"]
            if worker.get("busy") and worker.get("pid"):
                return worker["pid"]
            time.sleep(0.1)
        self.fail("任务没有进入运行态")

    def service(self, **overrides):
        """不起线程、不监听端口的 Service：直接单测内部方法（取消竞态、提交事务、卸载复查）。"""
        kwargs = dict(port=0, device="cpu", idle_timeout=0.0, cancel_grace=30.0,
                      log_file=os.path.join(self.tmp, "svc.log"),
                      worker_argv=[sys.executable, self.stub])
        kwargs.update(overrides)
        return serve.Service(serve.ServeConfig(**kwargs),
                             serve.JsonLogger(stream=io.StringIO(),
                                              path=kwargs["log_file"]))

    def make_job(self, svc, job_id="job-unit", **params):
        base = {"input": self.inputs["ok.wav"], "out_dir": self.out_dir,
                "model_id": "bandit_multi", "device": "cpu", "tracks": None,
                "overwrite": False, "client": "test", "project_id": "", "label": ""}
        base.update(params)
        job = serve.Job(job_id, base, "sess-unit")
        svc.jobs[job.id] = job
        return job


class TestProtocol(unittest.TestCase):
    def test_encode_decode_roundtrip(self):
        msg = proto.make_request(proto.OP_PING, {"a": 1}, session="s1")
        self.assertEqual(proto.decode(proto.encode(msg)), msg)

    def test_decode_rejects_garbage(self):
        for bad in (b"", b"   ", b"not json", b"[1,2]", b"\xff\xfe"):
            with self.assertRaises(proto.ProtocolError):
                proto.decode(bad)

    def test_version_mismatch_rejected(self):
        with self.assertRaises(proto.ProtocolError) as ctx:
            proto.check_version({"v": 99})
        self.assertEqual(ctx.exception.code, proto.ERR_UNSUPPORTED_VERSION)

    def test_normalize_job_defaults_and_errors(self):
        tmp = tempfile.mkdtemp()
        try:
            path = os.path.join(tmp, "a.wav")
            with open(path, "wb") as fh:
                fh.write(b"x")
            job = proto.normalize_job({"input": path, "engine": "bandit"})
            self.assertEqual(job["model_id"], "bandit_multi")
            self.assertEqual(job["device"], "cuda")
            self.assertIsNone(job["tracks"])
            self.assertEqual(job["out_dir"],
                             os.path.join(tmp, "stemdeck_out"))
            self.assertEqual(job["engine"], "bandit")

            with self.assertRaises(proto.ProtocolError):
                proto.normalize_job({"input": os.path.join(tmp, "无.wav"),
                                     "engine": "bandit"})
            with self.assertRaises(proto.ProtocolError):
                proto.normalize_job({"input": path, "engine": "nope"})
            with self.assertRaises(proto.ProtocolError):
                proto.normalize_job({"input": path, "engine": "bandit",
                                     "tracks": ["dialogue"]})
            with self.assertRaises(proto.ProtocolError):
                proto.normalize_job({"input": path})
            with self.assertRaises(proto.ProtocolError):
                proto.normalize_job({"input": path, "engine": "bandit",
                                     "device": "tpu"})
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def test_final_name_avoids_overwrite(self):
        tmp = tempfile.mkdtemp()
        try:
            self.assertEqual(proto.final_name(tmp, "a", "speech"), "a_speech.wav")
            open(os.path.join(tmp, "a_speech.wav"), "wb").close()
            self.assertEqual(proto.final_name(tmp, "a", "speech"), "a_speech_1.wav")
            open(os.path.join(tmp, "a_speech_1.wav"), "wb").close()
            self.assertEqual(proto.final_name(tmp, "a", "speech"), "a_speech_2.wav")
            self.assertEqual(proto.final_name(tmp, "a", "speech", True),
                             "a_speech.wav")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


class TestHandshake(ServeTestCase):
    def test_bad_token_rejected(self):
        info = self.start_server()
        cli = client_mod.Client(host=info["host"], port=info["port"],
                                token="不对的令牌", client="test")
        with self.assertRaises(client_mod.ServeError) as ctx:
            cli.connect()
        self.assertEqual(ctx.exception.code, proto.ERR_UNAUTHORIZED)

    def test_hello_required_before_other_ops(self):
        info = self.start_server()
        sock = socket.create_connection((info["host"], info["port"]), timeout=5)
        try:
            sock.sendall(proto.encode(proto.make_request(proto.OP_PING)))
            reply = proto.decode(sock.makefile("rb").readline())
            self.assertFalse(reply["ok"])
            self.assertEqual(reply["error"]["code"], proto.ERR_UNAUTHORIZED)
        finally:
            sock.close()

    def test_unknown_op_and_bad_version(self):
        info = self.start_server()
        sock = socket.create_connection((info["host"], info["port"]), timeout=5)
        reader = sock.makefile("rb")
        try:
            sock.sendall(proto.encode({"v": 99, "id": "v1", "op": "hello",
                                       "token": info["token"]}))
            reply = proto.decode(reader.readline())
            self.assertEqual(reply["error"]["code"], proto.ERR_UNSUPPORTED_VERSION)

            sock.sendall(proto.encode(proto.make_request(
                proto.OP_HELLO, {"client": "test"}, token=info["token"])))
            reply = proto.decode(reader.readline())
            self.assertTrue(reply["ok"], reply)
            session = reply["result"]["session"]

            sock.sendall(proto.encode(proto.make_request(
                "nope", {}, session=session)))
            reply = proto.decode(reader.readline())
            self.assertEqual(reply["error"]["code"], proto.ERR_UNKNOWN_OP)

            sock.sendall(proto.encode(proto.make_request(
                proto.OP_PING, {}, session="别人的会话")))
            reply = proto.decode(reader.readline())
            self.assertEqual(reply["error"]["code"], proto.ERR_UNAUTHORIZED)
        finally:
            sock.close()

    def test_client_reports_unavailable_when_no_server(self):
        cli = client_mod.Client(client="test")
        with self.assertRaises(client_mod.ServeUnavailable):
            cli.connect()


class TestJobs(ServeTestCase):
    def test_submit_wait_done_moves_outputs(self):
        self.start_server()
        cli = self.client()
        submitted = self.submit(cli, "ok.wav")
        job = cli.wait(submitted["job_id"])
        self.assertEqual(job["state"], proto.ST_DONE)
        self.assertEqual([o["name"] for o in job["outputs"]],
                         ["ok_speech.wav", "ok_music.wav"])
        self.assertEqual(self.out_files(), ["ok_music.wav", "ok_speech.wav"])
        for out in job["outputs"]:
            self.assertEqual(out["sha256"], sha256_file(out["path"]))
        self.assertEqual(job["timing"]["realtime"], 5.0)
        # 临时目录必须清掉
        self.assertFalse([n for n in self.out_files() if n.startswith(".stemdeck_tmp")])

    def test_progress_events_are_monotonic(self):
        self.start_server()
        cli = self.client()
        seen = []
        submitted = self.submit(cli, "ok.wav")
        cli.wait(submitted["job_id"], on_progress=lambda jid, d: seen.append(d))
        self.assertGreaterEqual(len(seen), 2)
        self.assertEqual([d["done"] for d in seen], sorted(d["done"] for d in seen))
        self.assertEqual(seen[-1]["done"], seen[-1]["total"])
        self.assertEqual(seen[-1]["percent"], 100.0)

    def test_naming_does_not_overwrite_by_default(self):
        os.makedirs(self.out_dir, exist_ok=True)
        with open(os.path.join(self.out_dir, "ok_speech.wav"), "wb") as fh:
            fh.write("旧文件".encode("utf-8"))
        self.start_server()
        cli = self.client()
        job = cli.wait(self.submit(cli, "ok.wav")["job_id"])
        names = sorted(o["name"] for o in job["outputs"])
        self.assertEqual(names, ["ok_music.wav", "ok_speech_1.wav"])
        with open(os.path.join(self.out_dir, "ok_speech.wav"), "rb") as fh:
            self.assertEqual(fh.read(), "旧文件".encode("utf-8"))

    def test_overwrite_flag_replaces(self):
        os.makedirs(self.out_dir, exist_ok=True)
        with open(os.path.join(self.out_dir, "ok_speech.wav"), "wb") as fh:
            fh.write("旧文件".encode("utf-8"))
        self.start_server()
        cli = self.client()
        job = cli.wait(self.submit(cli, "ok.wav", overwrite=True)["job_id"])
        self.assertEqual(sorted(o["name"] for o in job["outputs"]),
                         ["ok_music.wav", "ok_speech.wav"])
        self.assertNotEqual(sha256_file(os.path.join(self.out_dir, "ok_speech.wav")),
                            sha256_file(os.path.join(self.tmp, "ok.wav")))

    def test_job_error_is_explicit(self):
        self.start_server()
        cli = self.client()
        job = cli.wait(self.submit(cli, "error.wav")["job_id"])
        self.assertEqual(job["state"], proto.ST_FAILED)
        self.assertIn("故意报错", job["error"]["message"])
        self.assertEqual(self.out_files(), [])

    def test_worker_crash_fails_job_and_service_survives(self):
        self.start_server()
        cli = self.client()
        job = cli.wait(self.submit(cli, "crash.wav")["job_id"])
        self.assertEqual(job["state"], proto.ST_FAILED)
        self.assertEqual(job["error"]["code"], proto.ERR_WORKER_DIED)
        self.assertEqual(self.out_files(), [])
        # 服务还活着，下一个任务照常跑（子进程自动重建）
        self.assertTrue(cli.ping()["pong"])
        job2 = cli.wait(self.submit(cli, "ok.wav")["job_id"])
        self.assertEqual(job2["state"], proto.ST_DONE)

    def test_wait_is_not_capped_by_request_timeout(self):
        """wait() 不设超时时必须一直等：长任务不能被单次请求超时掐断。"""
        self.start_server()
        cli = self.client(timeout=1.0, heartbeat=0.4)
        job_id = self.submit(cli, "slow.wav")["job_id"]     # stub 约 2.4 s
        t0 = time.time()
        job = cli.wait(job_id)
        self.assertEqual(job["state"], proto.ST_DONE)
        self.assertGreater(time.time() - t0, 1.5, "任务没跑够时长，测不出问题")
        # 显式给了超时才会超时
        job_id2 = self.submit(cli, "slow.wav", out_dir=self.out_dir + "2")["job_id"]
        with self.assertRaises(client_mod.ServeTimeout):
            cli.wait(job_id2, timeout=0.5)
        cli.cancel(job_id2)

    def test_models_and_jobs_listing(self):
        self.start_server()
        cli = self.client()
        rows = cli.models()["models"]
        self.assertGreaterEqual(len(rows), 3)
        self.assertTrue(any(r["id"] == "bandit_multi" for r in rows))
        job_id = self.submit(cli, "ok.wav")["job_id"]
        cli.wait(job_id)
        self.assertEqual(cli.status(job_id)["job"]["state"], proto.ST_DONE)
        jobs = cli.jobs()["jobs"]
        self.assertEqual(jobs[0]["id"], job_id)
        self.assertIn("worker", cli.status())

    def test_submit_rejects_unknown_track_and_bad_input(self):
        self.start_server()
        cli = self.client()
        with self.assertRaises(client_mod.ServeError) as ctx:
            self.submit(cli, "ok.wav", tracks=["dialogue"])
        self.assertEqual(ctx.exception.code, proto.ERR_BAD_PARAMS)
        with self.assertRaises(client_mod.ServeError) as ctx:
            cli.submit(input=os.path.join(self.tmp, "没有这个.wav"),
                       model_id="bandit_multi", out_dir=self.out_dir)
        self.assertEqual(ctx.exception.code, proto.ERR_BAD_PARAMS)


class TestCancel(ServeTestCase):
    def test_cancel_queued_job_never_runs(self):
        self.start_server()
        cli = self.client()
        first = self.submit(cli, "slow.wav")
        second = self.submit(cli, "ok.wav")
        self.assertEqual(cli.cancel(second["job_id"])["cancelled"], True)
        self.assertEqual(cli.status(second["job_id"])["job"]["state"],
                         proto.ST_CANCELLED)
        self.assertEqual(cli.wait(first["job_id"])["state"], proto.ST_DONE)
        # 被取消的排队任务不留任何输出，只有第一个任务的两轨
        self.assertEqual(self.out_files(), ["slow_music.wav", "slow_speech.wav"])

    def test_cancel_running_job_is_soft(self):
        self.start_server(cancel_grace=20.0)
        cli = self.client()
        job_id = self.submit(cli, "slow.wav")["job_id"]
        time.sleep(0.4)
        cli.cancel(job_id)
        job = cli.wait(job_id)
        self.assertEqual(job["state"], proto.ST_CANCELLED)
        self.assertFalse(job["hard_killed"])
        self.assertEqual(self.out_files(), [])

    def test_cancel_running_job_hard_kills_worker_tree(self):
        self.start_server(cancel_grace=0.4)
        cli = self.client()
        job_id = self.submit(cli, "hang.wav")["job_id"]
        worker_pid = self._wait_busy(cli)
        cli.cancel(job_id)
        job = cli.wait(job_id, timeout=30)
        self.assertEqual(job["state"], proto.ST_CANCELLED)
        self.assertTrue(job["hard_killed"])
        self.assertEqual(self.out_files(), [])
        time.sleep(0.5)
        self.assertFalse(proto.is_pid_alive(worker_pid),
                         "推理子进程没被杀干净")


class TestIdleUnload(ServeTestCase):
    def test_model_unloads_after_idle_timeout(self):
        self.start_server(idle_timeout=1.0)
        cli = self.client()
        cli.wait(self.submit(cli, "ok.wav")["job_id"])
        st = cli.status()
        self.assertTrue(st["worker"]["running"])
        worker_pid = st["worker"]["pid"]
        deadline = time.time() + 20
        while time.time() < deadline:
            st = cli.status()
            if not st["worker"]["running"]:
                break
            time.sleep(0.3)
        self.assertFalse(st["worker"]["running"], "空载后模型没有卸载")
        self.assertIsNone(st["worker"]["model"])
        time.sleep(0.5)
        self.assertFalse(proto.is_pid_alive(worker_pid))
        # 卸载后还能再跑（子进程按需重建）
        job = cli.wait(self.submit(cli, "ok.wav")["job_id"])
        self.assertEqual(job["state"], proto.ST_DONE)


class TestWaitDoesNotBlockConnection(ServeTestCase):
    """wait 登记之后，同一条连接还必须能发 ping / cancel（协议级验证）。"""

    def test_ping_and_cancel_still_work_while_waiting(self):
        self.start_server()
        info = proto.read_serve_info()
        sock = socket.create_connection(("127.0.0.1", int(info["port"])))
        self.addCleanup(sock.close)
        rfile = sock.makefile("rb")
        self.addCleanup(rfile.close)

        def send(op, params, req_id, session=None, token=None):
            sock.sendall(proto.encode(proto.make_request(
                op, params, req_id=req_id, session=session, token=token)))

        def read_reply(req_id):
            deadline = time.time() + 30
            while time.time() < deadline:
                line = rfile.readline()
                if not line:
                    self.fail("连接被服务端关闭")
                msg = proto.decode(line)
                if msg.get("event"):
                    continue
                if msg.get("id") == req_id:
                    return msg
            self.fail("等不到 %s 的应答" % req_id)

        send(proto.OP_HELLO, {"client": "raw"}, "h1", None, info["token"])
        hello = read_reply("h1")
        self.assertTrue(hello["ok"])
        session = hello["result"]["session"]

        send(proto.OP_SUBMIT, {"input": self.inputs["slow.wav"],
                               "out_dir": self.out_dir,
                               "model_id": "bandit_multi", "device": "cpu"},
             "s1", session)
        job_id = read_reply("s1")["result"]["job_id"]

        send(proto.OP_WAIT, {"job_id": job_id}, "w1", session)   # 应答被推迟
        send(proto.OP_PING, {}, "p1", session)                   # 连接没被占住
        pong = read_reply("p1")
        self.assertTrue(pong["result"]["pong"])

        send(proto.OP_CANCEL, {"job_id": job_id}, "c1", session)
        cancelled = read_reply("c1")
        self.assertTrue(cancelled["result"].get("cancel_requested"))

        waited = read_reply("w1")
        self.assertEqual(waited["result"]["job"]["state"], proto.ST_CANCELLED)
        self.assertEqual(self.out_files(), [])


class TestShutdown(ServeTestCase):
    def test_shutdown_op_stops_service_and_cleans_up(self):
        # 这里的 Server 跑在测试进程内，所以不能靠 pid 判断停机；
        # 判据是：serve.json 被清掉、监听套接字关闭、推理子进程消失。
        self.start_server()
        cli = self.client()
        cli.wait(self.submit(cli, "ok.wav")["job_id"])
        worker_pid = cli.status()["worker"]["pid"]
        self.assertTrue(proto.is_pid_alive(worker_pid))

        res = cli.shutdown()
        self.assertTrue(res.get("bye"))

        deadline = time.time() + 20
        while time.time() < deadline:
            if proto.read_serve_info() is None:
                break
            time.sleep(0.2)
        self.assertIsNone(proto.read_serve_info(), "shutdown 之后 serve.json 还在")
        time.sleep(0.5)
        self.assertFalse(proto.is_pid_alive(worker_pid), "shutdown 之后推理子进程还残留")
        # 服务停了之后，新客户端必须明确报错而不是卡住
        with self.assertRaises(client_mod.ServeUnavailable):
            client_mod.Client(client="test").connect()
        self.server = None    # 已经停了，tearDown 不用再停一次


class TestServerKilled(ServeTestCase):
    def test_client_reports_connection_lost_not_hang(self):
        script = os.path.join(self.tmp, "run_server.py")
        with open(script, "w", encoding="utf-8") as fh:
            fh.write(SERVER_SCRIPT.format(
                src=SRC, log=os.path.join(self.tmp, "serve.log"),
                stub=self.stub))
        proc = subprocess.Popen([sys.executable, script], env=dict(os.environ))
        try:
            info = None
            deadline = time.time() + 60
            while time.time() < deadline:
                info = proto.read_serve_info()
                if info and proto.is_pid_alive(info.get("pid")):
                    break
                time.sleep(0.2)
            self.assertIsNotNone(info, "服务子进程没有起来")
            self.assertTrue(proto.is_pid_alive(info.get("pid")))

            cli = client_mod.Client(client="test", heartbeat=1.0)
            cli.connect()
            self.clients.append(cli)
            job_id = cli.submit(input=self.inputs["hang.wav"],
                                out_dir=self.out_dir, model_id="bandit_multi",
                                device="cpu")["job_id"]
            worker_pid = self._wait_busy(cli)

            kill_tree(proc.pid)
            if info and info.get("pid"):
                kill_tree(info["pid"])     # venv 的 python.exe 可能再拉起真正的进程
            t0 = time.time()
            with self.assertRaises(client_mod.ConnectionLost):
                cli.wait(job_id, timeout=30)
            self.assertLess(time.time() - t0, 20, "服务被杀后客户端没有及时报错")
            time.sleep(0.5)
            self.assertFalse(proto.is_pid_alive(worker_pid),
                             "服务被杀后推理子进程还残留")
        finally:
            kill_tree(proc.pid)
            try:
                proc.wait(timeout=10)
            except Exception:
                pass


class TestShutdownProcess(ServeTestCase):
    """服务跑在独立进程的主线程里：shutdown 之后必须自己收尾干净。

    回归：早先把 stop() 丢进守护线程，主线程一返回解释器就退出，
    结果 serve.json 没人删、serve_stopped 也不打——服务「停了但发现文件还在」。
    """

    def test_shutdown_removes_serve_file_and_process_exits(self):
        script = os.path.join(self.tmp, "run_server_shutdown.py")
        with open(script, "w", encoding="utf-8") as fh:
            fh.write(SERVER_SCRIPT.format(
                src=SRC, log=os.path.join(self.tmp, "serve.log"),
                stub=self.stub))
        proc = subprocess.Popen([sys.executable, script], env=dict(os.environ))
        try:
            info = None
            deadline = time.time() + 60
            while time.time() < deadline:
                info = proto.read_serve_info()
                if info and proto.is_pid_alive(info.get("pid")):
                    break
                time.sleep(0.2)
            self.assertIsNotNone(info, "服务子进程没有起来")

            cli = client_mod.Client(client="test", heartbeat=1.0)
            cli.connect()
            self.clients.append(cli)
            self.assertTrue(cli.shutdown().get("bye"))

            t0 = time.time()
            while time.time() - t0 < 20 and proto.read_serve_info() is not None:
                time.sleep(0.2)
            self.assertIsNone(proto.read_serve_info(),
                              "shutdown 之后 serve.json 还在（停机没做完进程就退出了）")
            try:
                proc.wait(timeout=20)
            except Exception:
                self.fail("shutdown 之后服务进程没有自己退出")
            with open(os.path.join(self.tmp, "serve.log"), "r",
                      encoding="utf-8", errors="replace") as fh:
                self.assertIn("serve_stopped", fh.read(),
                              "停机日志里没有 serve_stopped")
        finally:
            kill_tree(proc.pid)
            try:
                proc.wait(timeout=10)
            except Exception:
                pass


class TestWorkerReader(unittest.TestCase):
    """真实 worker 的读线程（轮询式，不阻塞读）。

    这里不加载模型，只验证指令能被子进程读下：分片写入、没有换行结尾、父进程直接
    关 stdin 三种路径。读线程改成 PeekNamedPipe 轮询后，这三条最容易写错。
    （读线程若阻塞在 readline 上，主线程 import scipy 扩展会死锁——见 worker.py 注释。）
    """

    def _spawn(self):
        env = dict(os.environ)
        env["PYTHONPATH"] = SRC + os.pathsep + env.get("PYTHONPATH", "")
        env["PYTHONUNBUFFERED"] = "1"
        env["PYTHONIOENCODING"] = "utf-8"
        flags = 0x08000000 if os.name == "nt" else 0
        proc = subprocess.Popen(
            [sys.executable, "-m", "stemdeck.worker"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, env=env, cwd=tempfile.gettempdir(),
            creationflags=flags)
        events = []
        lock = threading.Lock()

        def pump():
            for raw in proc.stdout:
                try:
                    msg = json.loads(raw.decode("utf-8", "replace"))
                except ValueError:
                    continue
                with lock:
                    events.append(msg)

        threading.Thread(target=pump, daemon=True).start()

        def wait_event(name, limit=120.0):
            t0 = time.time()
            while time.time() - t0 < limit:
                with lock:
                    for msg in events:
                        if msg.get("event") == name:
                            return msg
                time.sleep(0.05)
            return None

        return proc, wait_event

    def test_command_split_across_writes(self):
        proc, wait_event = self._spawn()
        try:
            self.assertIsNotNone(wait_event("ready"), "worker 子进程没起来")
            raw = b'{"op":"shutdown"}\n'
            proc.stdin.write(raw[:8])
            proc.stdin.flush()
            time.sleep(0.3)
            proc.stdin.write(raw[8:])
            proc.stdin.flush()
            self.assertIsNotNone(wait_event("bye", 30.0),
                                 "分片写入的指令没被读到")
            self.assertEqual(proc.wait(timeout=30), 0)
        finally:
            if proc.poll() is None:
                kill_tree(proc.pid)
            try:
                proc.stdout.close()
            except Exception:
                pass

    def test_command_without_newline_then_eof(self):
        proc, wait_event = self._spawn()
        try:
            self.assertIsNotNone(wait_event("ready"), "worker 子进程没起来")
            proc.stdin.write(b'{"op":"shutdown"}')     # 没有换行
            proc.stdin.flush()
            proc.stdin.close()                        # 父进程直接关管道
            self.assertIsNotNone(wait_event("bye", 30.0),
                                 "没换行的指令在 EOF 时没被处理")
            proc.wait(timeout=30)
        finally:
            if proc.poll() is None:
                kill_tree(proc.pid)
            try:
                proc.stdout.close()
            except Exception:
                pass


class _GateSocket(object):
    """假 socket：sendall 卡到 gate 放行（模拟「客户端一直不读」）。"""

    def __init__(self):
        self.sent = []
        self.gate = threading.Event()
        self.closed = False

    def sendall(self, data):
        self.gate.wait(15)
        self.sent.append(data)

    def shutdown(self, how):
        pass

    def close(self):
        self.closed = True


class _FakeWorker(object):
    """假推理子进程句柄：只记 close() 有没有被调用。"""

    def __init__(self, pid=4242):
        self.pid = pid
        self.alive = True
        self.loaded = None
        self.model_key = None
        self.closed = False

    def close(self, grace=5.0):
        self.closed = True
        self.alive = False


class _SilentServer(object):
    """假服务端：只对 reply_ops 里的操作回包，其余一律不回（测客户端超时/心跳）。"""

    def __init__(self, reply_ops=()):
        self.reply_ops = set(reply_ops)
        self.sock = socket.socket()
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(5)
        self.port = self.sock.getsockname()[1]
        self.conns = []
        self._stop = False
        threading.Thread(target=self._accept_loop, daemon=True).start()

    def _accept_loop(self):
        while not self._stop:
            try:
                conn, _addr = self.sock.accept()
            except OSError:
                return
            self.conns.append(conn)
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    def _serve(self, conn):
        try:
            rfile = conn.makefile("rb")
            while True:
                line = rfile.readline()
                if not line:
                    return
                try:
                    msg = proto.decode(line)
                except proto.ProtocolError:
                    continue
                if msg.get("op") in self.reply_ops:
                    conn.sendall(proto.encode(proto.make_response(
                        msg.get("id"),
                        {"session": "sess-fake", "protocol": proto.PROTOCOL_VERSION,
                         "pid": os.getpid(), "device": "cpu", "idle_timeout": 0.0,
                         "env": {}})))
        except OSError:
            return

    def close(self):
        self._stop = True
        for conn in self.conns:
            try:
                conn.close()
            except OSError:
                pass
        try:
            self.sock.close()
        except OSError:
            pass


class TestSessionChannels(unittest.TestCase):
    """审查 F8：应答与事件分通道，事件队列灌满也不能丢应答。"""

    def _session(self, start=True):
        sock = _GateSocket()
        sess = serve.Session("sess-unit", sock, ("127.0.0.1", 0),
                             serve.JsonLogger(stream=io.StringIO()))
        if start:
            sess.start()
        self.addCleanup(sess.close)
        return sess, sock

    def test_response_survives_full_event_queue(self):
        sess, sock = self._session()
        for i in range(serve.Session.EVENT_QUEUE_SIZE + 10):
            sess.send_event({"event": "progress", "n": i})
        self.assertGreater(sess.dropped, 0, "事件队列应该被灌满并开始丢事件")
        self.assertTrue(sess.send_response({"id": "r1", "ok": True, "result": {}}))
        self.assertEqual(sess.respq.qsize(), 1, "应答必须进无界队列")
        sock.gate.set()
        deadline = time.time() + 10
        while time.time() < deadline and not sock.sent:
            time.sleep(0.05)
        ids = []
        for blob in sock.sent:
            ids.append(json.loads(blob.decode("utf-8")).get("id"))
        self.assertIn("r1", ids, "应答被丢了：%r" % ids)

    def test_send_routes_events_and_responses(self):
        sess, _sock = self._session(start=False)   # 不起写线程，队列内容是确定的
        sess.send(proto.make_event(proto.EV_PROGRESS, "job-1", {"done": 1}))
        sess.send(proto.make_response("r2", {"pong": True}))
        sess.send(proto.make_error("r3", proto.ERR_INTERNAL, "炸了"))
        self.assertEqual(sess.evq.qsize(), 1, "事件必须走事件通道")
        self.assertEqual(sess.respq.qsize(), 2, "应答与错误必须走应答通道")


class TestClientTimeouts(unittest.TestCase):
    """审查 F8 / 测试报告低问题 9：超时即关连接回错误，心跳判定留余量。"""

    def test_request_timeout_closes_connection(self):
        srv = _SilentServer(reply_ops={proto.OP_HELLO})
        self.addCleanup(srv.close)
        cli = client_mod.Client(host="127.0.0.1", port=srv.port, token="t",
                                client="test", timeout=0.4, grace=0.2,
                                heartbeat=60.0)
        cli.connect()
        with self.assertRaises(client_mod.ServeTimeout):
            cli.ping()
        self.assertIsNone(cli.sock, "超时之后必须关掉连接，不能留一条半死连接")

    def test_wait_gives_up_instead_of_hanging_forever(self):
        srv = _SilentServer(reply_ops={proto.OP_HELLO})
        self.addCleanup(srv.close)
        cli = client_mod.Client(host="127.0.0.1", port=srv.port, token="t",
                                client="test", timeout=1.0, grace=0.2,
                                heartbeat=60.0, max_wait=0.4)
        cli.connect()
        t0 = time.time()
        with self.assertRaises(client_mod.ServeTimeout):
            cli.wait("job-x")          # 服务端永远不回 wait 的应答
        self.assertLess(time.time() - t0, 10, "慢服务端下 wait 不能一直挂着")
        self.assertIsNone(cli.sock)

    def test_heartbeat_loss_closes_connection(self):
        srv = _SilentServer(reply_ops={proto.OP_HELLO})
        self.addCleanup(srv.close)
        cli = client_mod.Client(host="127.0.0.1", port=srv.port, token="t",
                                client="test", timeout=60.0, grace=0.2,
                                heartbeat=0.2)
        cli.connect()
        t0 = time.time()
        with self.assertRaises(client_mod.ConnectionLost):
            cli.status()
        self.assertLess(time.time() - t0, 10)
        self.assertIsNone(cli.sock)

    def test_alive_but_silent_server_is_timeout_not_connection_lost(self):
        """服务端回 ping 但不回请求：按请求超时判定，不误判成连接丢失。"""
        srv = _SilentServer(reply_ops={proto.OP_HELLO, proto.OP_PING})
        self.addCleanup(srv.close)
        cli = client_mod.Client(host="127.0.0.1", port=srv.port, token="t",
                                client="test", timeout=0.6, grace=0.3,
                                heartbeat=0.2)
        cli.connect()
        with self.assertRaises(client_mod.ServeTimeout):
            cli.status()
        self.assertIsNone(cli.sock)


class _ScriptedServer(object):
    """假服务端：按脚本回原始行（测「id 为 None / 不匹配的错误行」客户端怎么处理）。

    script(msg) 返回要发的字节行列表；返回 None 或空列表表示这一条不回。
    """

    def __init__(self, script):
        self.script = script
        self.sock = socket.socket()
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(5)
        self.port = self.sock.getsockname()[1]
        self.conns = []
        self._stop = False
        threading.Thread(target=self._accept_loop, daemon=True).start()

    def _accept_loop(self):
        while not self._stop:
            try:
                conn, _addr = self.sock.accept()
            except OSError:
                return
            self.conns.append(conn)
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    def _serve(self, conn):
        try:
            rfile = conn.makefile("rb")
            while True:
                line = rfile.readline()
                if not line:
                    return
                try:
                    msg = proto.decode(line)
                except proto.ProtocolError:
                    continue
                for blob in (self.script(msg) or []):
                    conn.sendall(blob)
        except OSError:
            return

    def close(self):
        self._stop = True
        for conn in self.conns:
            try:
                conn.close()
            except OSError:
                pass
        try:
            self.sock.close()
        except OSError:
            pass


def _hello_reply(msg):
    return [proto.encode(proto.make_response(msg.get("id"), {
        "session": "sess-fake", "protocol": proto.PROTOCOL_VERSION,
        "pid": os.getpid(), "device": "cpu", "idle_timeout": 0.0, "env": {}}))]


class TestUnattributedErrors(unittest.TestCase):
    """复审 N3：服务端回 id 为 None / 不匹配的错误行时，客户端不崩、不挂。"""

    def _client(self, srv, **kwargs):
        cli = client_mod.Client(host="127.0.0.1", port=srv.port, token="t",
                                client="test", **kwargs)
        cli.connect()
        self.addCleanup(cli.close)
        return cli

    def test_error_without_id_raises_instead_of_hanging(self):
        """id 为 None 的错误（服务端还没解析出请求就回的）必须立刻报错并关连接。"""
        def script(msg):
            if msg.get("op") == proto.OP_HELLO:
                return _hello_reply(msg)
            return [proto.encode(proto.make_error(
                None, proto.ERR_BAD_REQUEST, "单行超过上限", "把请求拆小"))]

        srv = _ScriptedServer(script)
        self.addCleanup(srv.close)
        cli = self._client(srv, timeout=30.0, grace=1.0, heartbeat=60.0)
        t0 = time.time()
        with self.assertRaises(client_mod.ServeError) as ctx:
            cli.status()
        self.assertEqual(ctx.exception.code, proto.ERR_BAD_REQUEST)
        self.assertNotIsInstance(ctx.exception, client_mod.ServeTimeout)
        self.assertLess(time.time() - t0, 10, "不能挂到超时才报错")
        self.assertIsNone(cli.sock, "无法归属的错误之后必须关连接")

    def test_error_with_foreign_id_is_ignored_not_fatal(self):
        """id 是别的请求号（心跳 ping 的错误）：不崩，按自己的超时收口。"""
        def script(msg):
            if msg.get("op") == proto.OP_HELLO:
                return _hello_reply(msg)
            return [proto.encode(proto.make_error(
                "别人的请求号", proto.ERR_INTERNAL, "不是你的"))]

        srv = _ScriptedServer(script)
        self.addCleanup(srv.close)
        cli = self._client(srv, timeout=0.5, grace=0.2, heartbeat=60.0)
        t0 = time.time()
        with self.assertRaises(client_mod.ServeTimeout):
            cli.status()
        self.assertLess(time.time() - t0, 10, "不能永久挂着")
        self.assertIsNone(cli.sock)

    def test_error_without_id_while_waiting_does_not_hang(self):
        """wait 期间收到 id 为 None 的错误：同样立刻报错，不等 max_wait。"""
        def script(msg):
            if msg.get("op") == proto.OP_HELLO:
                return _hello_reply(msg)
            return [proto.encode(proto.make_error(
                None, proto.ERR_UNSUPPORTED_VERSION, "协议版本不匹配"))]

        srv = _ScriptedServer(script)
        self.addCleanup(srv.close)
        cli = self._client(srv, timeout=30.0, grace=1.0, heartbeat=60.0,
                           max_wait=30.0)
        t0 = time.time()
        with self.assertRaises(client_mod.ServeError) as ctx:
            cli.wait("job-x")
        self.assertEqual(ctx.exception.code, proto.ERR_UNSUPPORTED_VERSION)
        self.assertLess(time.time() - t0, 10)
        self.assertIsNone(cli.sock)


class TestSlowClient(ServeTestCase):
    """审查 F8：慢客户端（半天不读）最后仍然拿得到 wait 的终态应答。"""

    def test_deferred_wait_reply_reaches_slow_client(self):
        old = serve.Session.EVENT_QUEUE_SIZE
        serve.Session.EVENT_QUEUE_SIZE = 2       # 事件队列故意做小，容易灌满
        self.addCleanup(setattr, serve.Session, "EVENT_QUEUE_SIZE", old)
        info = self.start_server()
        sock = socket.create_connection((info["host"], int(info["port"])), timeout=10)
        self.addCleanup(sock.close)
        rfile = sock.makefile("rb")
        self.addCleanup(rfile.close)

        def send(op, params, req_id, session=None, token=None):
            sock.sendall(proto.encode(proto.make_request(
                op, params, req_id=req_id, session=session, token=token)))

        def read_reply(req_id, limit=30):
            deadline = time.time() + limit
            while time.time() < deadline:
                line = rfile.readline()
                if not line:
                    self.fail("连接被服务端关闭")
                msg = proto.decode(line)
                if msg.get("event"):
                    continue
                if msg.get("id") == req_id:
                    return msg
            self.fail("等不到 %s 的应答" % req_id)

        send(proto.OP_HELLO, {"client": "slow"}, "h1", None, info["token"])
        session = read_reply("h1")["result"]["session"]
        send(proto.OP_SUBMIT, {"input": self.inputs["slow.wav"],
                               "out_dir": self.out_dir,
                               "model_id": "bandit_multi", "device": "cpu"},
             "s1", session)
        job_id = read_reply("s1")["result"]["job_id"]
        send(proto.OP_WAIT, {"job_id": job_id, "timeout": 30}, "w1", session)

        time.sleep(4.0)      # 客户端完全不读：服务端的事件与应答全堆着
        waited = read_reply("w1", limit=30)
        self.assertTrue(waited["ok"], waited)
        self.assertEqual(waited["result"]["job"]["state"], proto.ST_DONE)
        self.assertEqual(self.out_files(), ["slow_music.wav", "slow_speech.wav"])


class TestCancelRace(ServeTestCase):
    """审查 F15：取消与执行线程撞车时，状态只收一次尾。"""

    def test_finish_is_idempotent(self):
        svc = self.service()
        job = self.make_job(svc)
        self.assertTrue(svc._finish(job, proto.ST_CANCELLED, note="排队中取消，未执行"))
        self.assertFalse(svc._finish(job, proto.ST_DONE, timing={"total": 1.0}),
                         "已经收过尾的任务不能再收一次")
        self.assertEqual(job.state, proto.ST_CANCELLED)
        self.assertEqual(job.note, "排队中取消，未执行")
        self.assertNotIn("total", job.timing)

    def test_cancel_of_queued_job_removes_it_atomically(self):
        svc = self.service()
        job = self.make_job(svc)
        svc.pending.append(job)
        res = svc._cancel(job.id)
        self.assertTrue(res.get("cancelled"))
        self.assertEqual(job.state, proto.ST_CANCELLED)
        self.assertEqual(list(svc.pending), [])

    def test_cancel_after_dequeue_uses_running_path(self):
        """执行线程已经 pop 走、状态还没改：取消不能当排队中取消直接收尾。"""
        svc = self.service()
        job = self.make_job(svc)
        svc.pending.append(job)
        svc.pending.popleft()                 # 执行线程取走了，state 还是 queued
        res = svc._cancel(job.id)
        self.assertNotIn("cancelled", res)
        self.assertTrue(res.get("cancel_requested"))
        self.assertFalse(job.done_event.is_set(), "不能在这里就把任务收成 cancelled")

    def test_execute_aborts_when_cancel_requested_before_start(self):
        svc = self.service()
        job = self.make_job(svc)
        svc.pending.append(job)
        svc.pending.popleft()
        svc._cancel(job.id)
        svc._execute(job)                     # 执行线程接手：必须直接收成 cancelled
        self.assertEqual(job.state, proto.ST_CANCELLED)
        self.assertTrue(job.done_event.is_set())
        self.assertIsNone(svc.busy_job)
        # 执行线程事后再想收成 done：幂等门拦下
        self.assertFalse(svc._finish(job, proto.ST_DONE))
        self.assertEqual(job.state, proto.ST_CANCELLED)

    def test_cancel_after_job_finished_reports_already_finished(self):
        svc = self.service()
        job = self.make_job(svc)
        svc._finish(job, proto.ST_DONE)
        res = svc._cancel(job.id)
        self.assertTrue(res.get("already_finished"))
        self.assertEqual(job.state, proto.ST_DONE)


class TestOwnerAuth(ServeTestCase):
    """S1 §11 收口（B1/B7）：任务只归提交会话，非 owner 的 status/wait/cancel 被拒。"""

    def _two_clients_one_job(self, input_name="ok.wav"):
        self.start_server()
        owner = self.client()
        other = self.client()
        job_id = self.submit(owner, input_name)["job_id"]
        return owner, other, job_id

    def test_non_owner_status_rejected(self):
        _owner, other, job_id = self._two_clients_one_job()
        with self.assertRaises(client_mod.ServeError) as ctx:
            other.status(job_id)
        self.assertEqual(ctx.exception.code, proto.ERR_UNAUTHORIZED)

    def test_non_owner_wait_rejected(self):
        _owner, other, job_id = self._two_clients_one_job()
        with self.assertRaises(client_mod.ServeError) as ctx:
            other.wait(job_id, timeout=5)
        self.assertEqual(ctx.exception.code, proto.ERR_UNAUTHORIZED)

    def test_non_owner_cancel_rejected(self):
        _owner, other, job_id = self._two_clients_one_job()
        with self.assertRaises(client_mod.ServeError) as ctx:
            other.cancel(job_id)
        self.assertEqual(ctx.exception.code, proto.ERR_UNAUTHORIZED)
        # 被拒之后：取消位与状态都没被触碰
        job = self.server.service.jobs[job_id]
        self.assertFalse(job.cancel_requested)

    def test_owner_status_wait_and_cancel_ok(self):
        owner, _other, job_id = self._two_clients_one_job()
        job = owner.status(job_id)["job"]
        self.assertEqual(job["id"], job_id)
        done = owner.wait(job_id)
        self.assertEqual(done["state"], proto.ST_DONE)
        # 终态再取消：幂等回执 already_finished
        res = owner.cancel(job_id)
        self.assertTrue(res.get("already_finished"))

    def test_non_owner_cancel_leaves_job_intact(self):
        owner, other, job_id = self._two_clients_one_job()
        with self.assertRaises(client_mod.ServeError) as ctx:
            other.cancel(job_id)
        self.assertEqual(ctx.exception.code, proto.ERR_UNAUTHORIZED)
        job = self.server.service.jobs[job_id]
        self.assertFalse(job.cancel_requested)
        self.assertIn(job.state, (proto.ST_QUEUED, proto.ST_LOADING,
                                  proto.ST_RUNNING, proto.ST_WRITING))
        # owner 不受影响，照常等到完成
        done = owner.wait(job_id)
        self.assertEqual(done["state"], proto.ST_DONE)

    def test_disconnected_owner_finish_does_not_hang(self):
        self.start_server()
        cli = self.client()
        job_id = self.submit(cli, "ok.wav")["job_id"]
        cli.close()                      # owner 直接断开，不留等待登记
        svc = self.server.service
        deadline = time.time() + 30
        while time.time() < deadline:
            if svc.jobs[job_id].done_event.is_set():
                break
            time.sleep(0.1)
        self.assertTrue(svc.jobs[job_id].done_event.is_set(),
                        "owner 断开后任务应当照常收尾，不能挂死")
        self.server.stop()               # 停机收尾同样不能挂死


class TestEventRouting(ServeTestCase):
    """B5-min：任务事件只投 owner 会话；不新增 subscribe op，只收窄 broadcast 范围。"""

    def test_job_events_only_reach_owner(self):
        self.start_server()
        owner = self.client()
        other = self.client()
        owner_events, other_events = [], []
        owner.on_event = owner_events.append
        other.on_event = other_events.append
        job_id = self.submit(owner, "ok.wav")["job_id"]
        owner.wait(job_id)
        self.assertTrue([e for e in owner_events if e.get("job_id") == job_id],
                        "owner 必须收到本任务事件")
        self.assertFalse([e for e in other_events if e.get("job_id") == job_id],
                         "非 owner 会话收不到别人任务的事件")

    def test_two_owners_receive_only_their_own_events(self):
        self.start_server()
        a = self.client()
        b = self.client()
        a_events, b_events = [], []
        a.on_event = a_events.append
        b.on_event = b_events.append
        job_a = self.submit(a, "ok.wav")["job_id"]
        job_b = self.submit(b, "ok.wav")["job_id"]
        a.wait(job_a)
        b.wait(job_b)
        self.assertTrue([e for e in a_events if e.get("job_id") == job_a])
        self.assertFalse([e for e in a_events if e.get("job_id") == job_b],
                         "会话 A 不该收到会话 B 任务的事件")
        self.assertTrue([e for e in b_events if e.get("job_id") == job_b])
        self.assertFalse([e for e in b_events if e.get("job_id") == job_a],
                         "会话 B 不该收到会话 A 任务的事件")


class TestOutputCommit(ServeTestCase):
    """审查 F17（提交事务）与 F18（写盘阶段取消）。"""

    def _prepare(self, keys=("speech", "music")):
        out_dir = os.path.join(self.tmp, "commit_out")
        tmp_dir = os.path.join(out_dir, ".stemdeck_tmp_job-commit")
        os.makedirs(tmp_dir, exist_ok=True)
        srcs = []
        for key in keys:
            path = os.path.join(tmp_dir, "ok_%s.wav" % key)
            with open(path, "wb") as fh:
                fh.write(("stub-%s" % key).encode("utf-8"))
            srcs.append(path)
        svc = self.service()
        job = self.make_job(svc, job_id="job-commit", out_dir=out_dir)
        job.tmp_dir = tmp_dir
        ev = {"outputs": [{"key": key, "name": "ok_%s.wav" % key, "tmp": src}
                          for key, src in zip(keys, srcs)],
              "timing": {"total": 1.0}}
        return svc, job, ev, out_dir

    def test_commit_moves_all_outputs(self):
        svc, job, ev, out_dir = self._prepare()
        svc._commit_outputs(job, ev)
        self.assertEqual(job.state, proto.ST_DONE)
        self.assertEqual(sorted(os.listdir(out_dir)), ["ok_music.wav", "ok_speech.wav"])
        self.assertEqual(sorted(o["name"] for o in job.outputs),
                         ["ok_music.wav", "ok_speech.wav"])

    def test_commit_skipped_when_cancel_requested(self):
        svc, job, ev, out_dir = self._prepare()
        job.cancel_requested = True
        svc._commit_outputs(job, ev)
        self.assertEqual(job.state, proto.ST_CANCELLED)
        self.assertEqual(os.listdir(out_dir), [], "取消后一个正式文件都不许出现")
        self.assertEqual(job.outputs, [])

    def test_commit_rolls_back_when_promotion_fails(self):
        svc, job, ev, out_dir = self._prepare()
        real = os.replace
        calls = {"n": 0}

        def flaky(src, dst):
            calls["n"] += 1
            if calls["n"] == 4:        # 阶段二第 2 个产物转正时炸
                raise OSError("模拟磁盘错误")
            return real(src, dst)

        with mock.patch.object(serve.os, "replace", flaky):
            with self.assertRaises(OSError):
                svc._commit_outputs(job, ev)
        left = sorted(os.listdir(out_dir))
        self.assertFalse([n for n in left if n.endswith(".wav")],
                         "回滚后不能留半成品：%r" % left)
        self.assertFalse([n for n in left if n.startswith(".stemdeck_commit_")],
                         "回滚后不能留临时名：%r" % left)
        self.assertNotEqual(job.state, proto.ST_DONE)

    def test_commit_restores_overwritten_file_on_failure(self):
        out_dir = os.path.join(self.tmp, "commit_out2")
        tmp_dir = os.path.join(out_dir, ".stemdeck_tmp_job-commit")
        os.makedirs(tmp_dir, exist_ok=True)
        old = os.path.join(out_dir, "ok_speech.wav")
        with open(old, "wb") as fh:
            fh.write("旧文件".encode("utf-8"))
        srcs = []
        for key in ("speech", "music"):
            path = os.path.join(tmp_dir, "ok_%s.wav" % key)
            with open(path, "wb") as fh:
                fh.write(("新-%s" % key).encode("utf-8"))
            srcs.append(path)
        svc = self.service()
        job = self.make_job(svc, job_id="job-commit", out_dir=out_dir, overwrite=True)
        job.tmp_dir = tmp_dir
        ev = {"outputs": [{"key": "speech", "name": "ok_speech.wav", "tmp": srcs[0]},
                          {"key": "music", "name": "ok_music.wav", "tmp": srcs[1]}],
              "timing": {}}
        real = os.replace
        calls = {"n": 0}

        def flaky(src, dst):
            calls["n"] += 1
            if calls["n"] == 5:        # 阶段二第 2 个产物转正时炸（第 1 个先备份再转正）
                raise OSError("模拟磁盘错误")
            return real(src, dst)

        with mock.patch.object(serve.os, "replace", flaky):
            with self.assertRaises(OSError):
                svc._commit_outputs(job, ev)
        with open(old, "rb") as fh:
            self.assertEqual(fh.read(), "旧文件".encode("utf-8"),
                             "覆盖模式下回滚必须还原旧文件")
        self.assertFalse(os.path.exists(os.path.join(out_dir, "ok_music.wav")))

    def test_successful_overwrite_removes_backup(self):
        """复审 N1：成功覆盖之后不能留 .stemdeck_rollback_* 备份（旧版本永久残留）。"""
        out_dir = os.path.join(self.tmp, "commit_out3")
        tmp_dir = os.path.join(out_dir, ".stemdeck_tmp_job-commit")
        os.makedirs(tmp_dir, exist_ok=True)
        old = os.path.join(out_dir, "ok_speech.wav")
        with open(old, "wb") as fh:
            fh.write("旧文件".encode("utf-8"))
        srcs = []
        for key in ("speech", "music"):
            path = os.path.join(tmp_dir, "ok_%s.wav" % key)
            with open(path, "wb") as fh:
                fh.write(("新-%s" % key).encode("utf-8"))
            srcs.append(path)
        svc = self.service()
        job = self.make_job(svc, job_id="job-commit", out_dir=out_dir, overwrite=True)
        job.tmp_dir = tmp_dir
        ev = {"outputs": [{"key": "speech", "name": "ok_speech.wav", "tmp": srcs[0]},
                          {"key": "music", "name": "ok_music.wav", "tmp": srcs[1]}],
              "timing": {}}

        svc._commit_outputs(job, ev)

        self.assertEqual(job.state, proto.ST_DONE)
        left = sorted(os.listdir(out_dir))
        self.assertEqual(left, ["ok_music.wav", "ok_speech.wav"],
                         "成功覆盖后输出目录只能有正式文件：%r" % left)
        self.assertFalse([n for n in left if ".stemdeck_rollback_" in n])
        with open(old, "rb") as fh:
            self.assertEqual(fh.read(), "新-speech".encode("utf-8"),
                             "正式文件必须是新版本")


class TestDirectoryCollision(ServeTestCase):
    """P4：产物名与已有目录撞名时，一律不挪、不覆盖，显式失败。"""

    def _prepare_collision(self, target, overwrite):
        out_dir = os.path.join(self.tmp, "commit_out_dir")
        tmp_dir = os.path.join(out_dir, ".stemdeck_tmp_job-commit")
        os.makedirs(tmp_dir, exist_ok=True)
        speech_final = os.path.join(out_dir, "ok_speech.wav")
        if target == "dir":
            os.makedirs(speech_final, exist_ok=True)
            with open(os.path.join(speech_final, "保留标记.txt"), "wb") as fh:
                fh.write("用户目录里的东西".encode("utf-8"))
        else:
            with open(speech_final, "wb") as fh:
                fh.write("旧文件".encode("utf-8"))
        srcs = []
        for key in ("speech", "music"):
            path = os.path.join(tmp_dir, "ok_%s.wav" % key)
            with open(path, "wb") as fh:
                fh.write(("新-%s" % key).encode("utf-8"))
            srcs.append(path)
        svc = self.service()
        job = self.make_job(svc, job_id="job-commit", out_dir=out_dir,
                            overwrite=overwrite)
        job.tmp_dir = tmp_dir
        ev = {"outputs": [{"key": "speech", "name": "ok_speech.wav",
                           "tmp": srcs[0]},
                          {"key": "music", "name": "ok_music.wav",
                           "tmp": srcs[1]}],
              "timing": {}}
        return svc, job, ev, out_dir, speech_final

    def test_commit_rejects_directory_target_overwrite_false(self):
        svc, job, ev, out_dir, final_dir = self._prepare_collision("dir", False)
        with self.assertRaises(RuntimeError) as ctx:
            svc._commit_outputs(job, ev)
        self.assertIn("目录", str(ctx.exception))
        # 目录原样保留，没有被改名挪走，里面的标记文件还在
        self.assertTrue(os.path.isdir(final_dir))
        self.assertTrue(os.path.exists(os.path.join(final_dir, "保留标记.txt")))
        leftovers = os.listdir(out_dir)
        self.assertFalse([n for n in leftovers if n.endswith(
            ".stemdeck_rollback_job-commit")], "目录不能被挪成备份残骸")
        self.assertFalse([n for n in leftovers if n.startswith(
            ".stemdeck_commit_")], "回滚后不能留提交暂存名")
        self.assertNotEqual(job.state, proto.ST_DONE)

    def test_commit_rejects_directory_target_overwrite_true(self):
        svc, job, ev, out_dir, final_dir = self._prepare_collision("dir", True)
        with self.assertRaises(RuntimeError) as ctx:
            svc._commit_outputs(job, ev)
        self.assertIn("目录", str(ctx.exception))
        # overwrite=true 也不例外：目录不挪、不覆盖
        self.assertTrue(os.path.isdir(final_dir))
        self.assertTrue(os.path.exists(os.path.join(final_dir, "保留标记.txt")))
        leftovers = os.listdir(out_dir)
        self.assertFalse([n for n in leftovers if n.endswith(
            ".stemdeck_rollback_job-commit")], "目录不能被挪成备份残骸")
        self.assertNotEqual(job.state, proto.ST_DONE)

    def test_commit_file_overwrite_true_removes_backup(self):
        svc, job, ev, out_dir, final = self._prepare_collision("file", True)
        svc._commit_outputs(job, ev)
        self.assertEqual(job.state, proto.ST_DONE)
        left = sorted(os.listdir(out_dir))
        self.assertEqual(left, ["ok_music.wav", "ok_speech.wav"])
        self.assertFalse([n for n in left if ".stemdeck_rollback_" in n],
                         "成功覆盖后备份必须删净")
        with open(final, "rb") as fh:
            self.assertEqual(fh.read(), "新-speech".encode("utf-8"),
                             "正式文件必须是新版本")

    def test_commit_file_overwrite_false_adds_suffix(self):
        svc, job, ev, out_dir, final = self._prepare_collision("file", False)
        svc._commit_outputs(job, ev)
        self.assertEqual(job.state, proto.ST_DONE)
        names = sorted(o["name"] for o in job.outputs)
        self.assertEqual(names, ["ok_music.wav", "ok_speech_1.wav"])
        with open(final, "rb") as fh:
            self.assertEqual(fh.read(), "旧文件".encode("utf-8"),
                             "不覆盖时旧文件必须原样保留")


class TestSweepCommitLeftovers(ServeTestCase):
    """复审 N2：提交阶段被强杀，sweep_inflight 要能把提交暂存名与备份一起收掉。"""

    def _dead_pid(self):
        proc = subprocess.Popen([sys.executable, "-c", "pass"])
        proc.wait()
        self.assertFalse(proto.is_pid_alive(proc.pid))
        return proc.pid

    def test_sweep_removes_stage_and_restores_backup(self):
        out_dir = os.path.join(self.tmp, "sweep_out")
        tmp_dir = os.path.join(out_dir, ".stemdeck_tmp_job-killed")
        os.makedirs(tmp_dir, exist_ok=True)
        stage = os.path.join(out_dir, ".stemdeck_commit_job-killed_0")
        with open(stage, "wb") as fh:
            fh.write(b"new")
        backup = os.path.join(out_dir, "ok_speech.wav.stemdeck_rollback_job-killed")
        with open(backup, "wb") as fh:
            fh.write("旧文件".encode("utf-8"))
        # 别的任务的暂存名不能被误伤
        other = os.path.join(out_dir, ".stemdeck_commit_job-other_0")
        with open(other, "wb") as fh:
            fh.write(b"other")

        svc = self.service()
        svc._inflight_write([{"pid": self._dead_pid(), "tmp_dir": tmp_dir,
                              "at": proto.iso_now()}])
        removed = svc.sweep_inflight()

        self.assertIn(tmp_dir, removed)
        self.assertFalse(os.path.isdir(tmp_dir), "临时目录必须被清掉")
        self.assertFalse(os.path.exists(stage), "提交暂存名必须被清掉")
        self.assertFalse(os.path.exists(backup), "备份不能留在输出目录里")
        restored = os.path.join(out_dir, "ok_speech.wav")
        with open(restored, "rb") as fh:
            self.assertEqual(fh.read(), "旧文件".encode("utf-8"),
                             "备份必须还原成正式文件名，否则旧产物等于丢了")
        self.assertTrue(os.path.exists(other), "别的任务的暂存名不能动")

    def test_sweep_keeps_leftovers_of_live_service(self):
        out_dir = os.path.join(self.tmp, "sweep_out2")
        tmp_dir = os.path.join(out_dir, ".stemdeck_tmp_job-alive")
        os.makedirs(tmp_dir, exist_ok=True)
        stage = os.path.join(out_dir, ".stemdeck_commit_job-alive_0")
        with open(stage, "wb") as fh:
            fh.write(b"new")

        svc = self.service()
        svc._inflight_write([{"pid": os.getpid(), "tmp_dir": tmp_dir,
                              "at": proto.iso_now()}])
        svc.sweep_inflight()

        self.assertTrue(os.path.isdir(tmp_dir), "活着的服务的临时目录不能动")
        self.assertTrue(os.path.exists(stage), "活着的服务的提交暂存名不能动")


class TestIdleUnloadVsNewJob(ServeTestCase):
    """审查 F16：等锁期间来了新任务，卸载必须放弃。"""

    def test_unload_skipped_when_job_started_meanwhile(self):
        svc = self.service()
        worker = _FakeWorker()
        svc.worker = worker
        job = self.make_job(svc)
        svc.busy_job = job
        self.assertFalse(svc._unload_worker("idle", expect_worker=worker))
        self.assertFalse(worker.closed, "有任务在跑时不能关 worker")
        self.assertIs(svc.worker, worker)

    def test_unload_skipped_when_worker_was_replaced(self):
        svc = self.service()
        expect = _FakeWorker(pid=1)
        svc.worker = _FakeWorker(pid=2)
        self.assertFalse(svc._unload_worker("idle", expect_worker=expect))
        self.assertFalse(svc.worker.closed, "worker 已经换过了，不能关新的")

    def test_unload_proceeds_when_idle_and_same_worker(self):
        svc = self.service()
        worker = _FakeWorker()
        svc.worker = worker
        self.assertTrue(svc._unload_worker("idle", expect_worker=worker))
        self.assertTrue(worker.closed)
        self.assertIsNone(svc.worker)

    def test_running_job_is_not_killed_by_unload(self):
        self.start_server(idle_timeout=0.0)
        cli = self.client()
        job_id = self.submit(cli, "slow.wav")["job_id"]
        worker_pid = self._wait_busy(cli)
        svc = self.server.service
        self.assertFalse(svc._unload_worker("idle", expect_worker=svc.worker))
        job = cli.wait(job_id, timeout=30)
        self.assertEqual(job["state"], proto.ST_DONE)
        self.assertTrue(proto.is_pid_alive(worker_pid))


class TestDeviceFallback(ServeTestCase):
    """审查 F42：不做静默 CPU 回退——要么直接拒绝，要么把警告显式送到客户端。"""

    def test_submit_rejects_cuda_when_worker_reports_no_cuda(self):
        self.start_server(device="cpu")
        cli = self.client()
        cli.wait(self.submit(cli, "ok.wav")["job_id"])    # 拉起 worker，env_info 已知
        with self.assertRaises(client_mod.ServeError) as ctx:
            self.submit(cli, "ok.wav", device="cuda")
        self.assertEqual(ctx.exception.code, proto.ERR_DEVICE_UNAVAILABLE)

    def test_device_mismatch_becomes_job_warning_and_client_warning(self):
        os.environ["STUB_DEVICE"] = "cpu"
        self.addCleanup(os.environ.pop, "STUB_DEVICE", None)
        self.start_server(device="cpu")
        cli = self.client()
        seen = []
        cli.on_warning = lambda jid, data: seen.append(data.get("message"))
        job = cli.wait(self.submit(cli, "ok.wav", device="cuda")["job_id"])
        self.assertEqual(job["state"], proto.ST_DONE)
        self.assertTrue(job["warnings"], "任务里必须记下设备偏差")
        self.assertIn("cpu", job["warnings"][0])
        self.assertTrue(seen, "客户端必须收到 warning 事件")
        self.assertTrue(cli.warnings, "客户端必须把 warning 存下来")

    def _run_cli(self, device):
        env = dict(os.environ)
        env["PYTHONPATH"] = SRC + os.pathsep + env.get("PYTHONPATH", "")
        env["PYTHONIOENCODING"] = "utf-8"
        return subprocess.run(
            [sys.executable, "-m", "stemdeck.cli", "separate",
             self.inputs["ok.wav"], "--model", "bandit_multi",
             "--out", self.out_dir, "--device", device, "--serve"],
            env=env, capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=180)

    def test_cli_prints_device_warning(self):
        os.environ["STUB_DEVICE"] = "cpu"
        self.addCleanup(os.environ.pop, "STUB_DEVICE", None)
        self.start_server(device="cpu")
        out = self._run_cli("cuda")
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        self.assertIn("警告", out.stdout, out.stdout + out.stderr)
        self.assertIn("cpu", out.stdout)

    def test_cli_reports_device_rejection(self):
        self.start_server(device="cpu")
        cli = self.client()
        cli.wait(self.submit(cli, "ok.wav")["job_id"])    # 让服务知道本机没有 CUDA
        out = self._run_cli("cuda")
        self.assertEqual(out.returncode, 3, out.stdout + out.stderr)
        self.assertIn("cuda", out.stdout + out.stderr)
        self.assertIn("device_unavailable", out.stdout + out.stderr)


class TestConnectionLimits(ServeTestCase):
    """审查 F2：握手限时 + 并发连接上限。"""

    def test_handshake_timeout_closes_connection(self):
        info = self.start_server(handshake_timeout=0.5)
        sock = socket.create_connection((info["host"], int(info["port"])), timeout=10)
        self.addCleanup(sock.close)
        rfile = sock.makefile("rb")
        self.addCleanup(rfile.close)
        line = rfile.readline()
        self.assertTrue(line, "服务端应该先回一条错误再断开")
        reply = proto.decode(line)
        self.assertFalse(reply["ok"])
        self.assertEqual(reply["error"]["code"], proto.ERR_UNAUTHORIZED)
        self.assertIn("握手超时", reply["error"]["message"])

    def test_too_many_sessions_rejected(self):
        info = self.start_server(max_sessions=1)
        self.client()                       # 占住唯一的会话名额
        deadline = time.time() + 10
        while time.time() < deadline and len(self.server.service.sessions) < 1:
            time.sleep(0.05)
        sock = socket.create_connection((info["host"], int(info["port"])), timeout=10)
        self.addCleanup(sock.close)
        rfile = sock.makefile("rb")
        self.addCleanup(rfile.close)
        line = rfile.readline()
        self.assertTrue(line, "超过上限的连接应该收到错误")
        reply = proto.decode(line)
        self.assertEqual(reply["error"]["code"], proto.ERR_TOO_MANY_SESSIONS)


WORKER_WRITE_CANCEL_SCRIPT = '''# -*- coding: utf-8 -*-
"""审查 F18：worker 写盘阶段的取消位检查。

必须跑在子进程里：worker.py 导入时会把 stdout 改成 stderr、协议走 dup 出来的 fd。
"""
import json
import os
import sys

sys.path.insert(0, "__SRC__")

from stemdeck import worker


class Tensor(object):
    def __init__(self, n):
        self.shape = (2, n)

    def abs(self):
        return self

    def max(self):
        return 0.5


class FakeCuda(object):
    def is_available(self):
        return False

    def device_count(self):
        return 0

    def reset_peak_memory_stats(self):
        pass

    def max_memory_allocated(self):
        return 0


class FakeTorch(object):
    cuda = FakeCuda()


class FakeEngine(object):
    device = "cpu"
    sample_rate = 48000

    def __init__(self, cancel_at=None):
        self.cancel_at = cancel_at

    def separate(self, wav, progress=None, cancel=None):
        if progress:
            progress(1, 1)
        if self.cancel_at == "after_separate":
            worker._CANCEL.set()
        return {"speech": Tensor(10), "music": Tensor(10)}

    def filter_tracks(self, stems, tracks):
        return stems


class FakeAudio(object):
    def __init__(self, cancel_at=None):
        self.cancel_at = cancel_at
        self.written = []

    def load_audio(self, path, sr):
        return Tensor(10), sr

    def save_wav(self, path, tensor, sr, overwrite=False):
        with open(path, "wb") as fh:
            fh.write(b"stub")
        self.written.append(path)
        if self.cancel_at == "first_track" and len(self.written) == 1:
            worker._CANCEL.set()
        if self.cancel_at == "last_track" and len(self.written) == 2:
            worker._CANCEL.set()
        return path


class Cancelled(Exception):
    pass


def run(cancel_at, base):
    tag = cancel_at or "none"
    tmp_dir = os.path.join(base, "tmp_%s" % tag)
    out_dir = os.path.join(base, "out_%s" % tag)
    os.makedirs(tmp_dir, exist_ok=True)
    os.makedirs(out_dir, exist_ok=True)
    events = []
    worker.emit = lambda obj: events.append(obj)
    worker.S.engine = FakeEngine(cancel_at)
    worker.S.key = ("bandit_multi", "cpu")
    worker._CANCEL.clear()
    with worker._CANCEL_LOCK:
        worker._CANCEL_JOBS.clear()
        worker._CURRENT_JOB[0] = "job-probe"
    audio = FakeAudio(cancel_at)
    msg = {"job": {"job_id": "job-probe", "input": os.path.join(base, "in.wav"),
                   "out_dir": out_dir, "tmp_dir": tmp_dir,
                   "model_id": "bandit_multi", "device": "cpu",
                   "tracks": None, "overwrite": False}}
    raised = None
    try:
        worker._op_run(msg, FakeTorch(), audio, Cancelled)
    except Cancelled:
        raised = "Cancelled"
    except Exception as exc:
        raised = "%s: %s" % (type(exc).__name__, exc)
    worker._CANCEL.clear()
    with worker._CANCEL_LOCK:
        worker._CURRENT_JOB[0] = None
    return {"cancel_at": tag, "raised": raised,
            "result_events": len([e for e in events if e.get("event") == "result"]),
            "written": len(audio.written),
            "tmp_left": os.path.isdir(tmp_dir),
            "out_files": sorted(os.listdir(out_dir))}


base = sys.argv[1]
report = [run(None, base), run("after_separate", base),
          run("first_track", base), run("last_track", base)]
with open(sys.argv[2], "w", encoding="utf-8") as fh:
    json.dump(report, fh, ensure_ascii=False)
'''


class TestWorkerWriteCancel(ServeTestCase):
    """审查 F18：写盘前/中/后都必须看取消位，取消后不许再报 result。"""

    def test_cancel_during_writing_never_reports_result(self):
        script = os.path.join(self.tmp, "probe_write_cancel.py")
        with open(script, "w", encoding="utf-8") as fh:
            fh.write(WORKER_WRITE_CANCEL_SCRIPT.replace("__SRC__", SRC))
        verdict = os.path.join(self.tmp, "verdict.json")
        base = os.path.join(self.tmp, "probe")
        os.makedirs(base, exist_ok=True)
        proc = subprocess.run([sys.executable, script, base, verdict],
                              capture_output=True, timeout=120)
        self.assertEqual(proc.returncode, 0,
                         proc.stderr.decode("utf-8", "replace"))
        with open(verdict, "r", encoding="utf-8") as fh:
            report = {row["cancel_at"]: row for row in json.load(fh)}

        control = report["none"]
        self.assertIsNone(control["raised"], control)
        self.assertEqual(control["result_events"], 1)
        self.assertEqual(control["written"], 2)

        for tag in ("after_separate", "first_track", "last_track"):
            row = report[tag]
            self.assertEqual(row["raised"], "Cancelled", row)
            self.assertEqual(row["result_events"], 0,
                             "%s：取消后不许再报 result" % tag)
            self.assertFalse(row["tmp_left"], "%s：临时目录必须清掉" % tag)
            self.assertEqual(row["out_files"], [], "%s：输出目录必须干净" % tag)
        self.assertEqual(report["after_separate"]["written"], 0,
                         "推理后取消：一轨都不该写")
        self.assertEqual(report["first_track"]["written"], 1,
                         "写到一半取消：已写的这一轨必须作废")
        self.assertEqual(report["last_track"]["written"], 2,
                         "最后一轨写完才取消：同样不许报 result")


if __name__ == "__main__":
    unittest.main()
