# -*- coding: utf-8 -*-
"""服务层单测（不加载 torch、不碰权重）：协议、握手、队列、取消、空闲卸载、进程被杀。

    python -m unittest discover -s tests -v

推理子进程用一个桩（stub_worker）顶替：它按同一套 JSON 行协议说话，
可以按输入文件名切换「正常 / 慢 / 挂住 / 崩溃 / 报错」五种行为。
"""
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
            emit({"event": "loaded", "req": msg.get("id"),
                  "model_id": msg["model_id"], "device": msg.get("device"),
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


if __name__ == "__main__":
    unittest.main()
