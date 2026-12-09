# -*- coding: utf-8 -*-
"""Woosh 子进程客户端（跑在 StemDeck 的 py3.9 里）。

只做三件事：把 Python 3.12 环境拉起来、按行收发 JSON、把事件转给界面。
同一时刻只允许一个请求；界面用一个后台线程串行调用即可。
"""
import json
import os
import subprocess
import threading
from collections import deque

from . import catalog

WORKER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "worker_main.py")
CREATE_NO_WINDOW = 0x08000000 if os.name == "nt" else 0


class SfxError(RuntimeError):
    def __init__(self, message, traceback_text="", hint=""):
        super().__init__(message)
        self.message = message
        self.traceback_text = traceback_text
        self.hint = hint


class SfxCancelled(RuntimeError):
    """用户点了停止：进程已被杀掉，模型需要重新加载。"""


class SfxBridge(object):
    def __init__(self, on_stderr=None):
        self._proc = None
        self._on_stderr = on_stderr
        self._stderr_tail = deque(maxlen=120)
        self._cancelled = False
        self._lock = threading.Lock()

    # -- 进程 -----------------------------------------------------------
    @property
    def alive(self):
        return self._proc is not None and self._proc.poll() is None

    def start(self):
        if self.alive:
            return
        missing = []
        py = catalog.python_exe()
        root = catalog.repo()
        if not os.path.isfile(py):
            missing.append("Woosh 解释器：%s" % py)
        if not os.path.isdir(root):
            missing.append("Woosh 源码目录：%s" % root)
        if missing:
            raise SfxError("Woosh 环境不完整", hint="缺：" + "；".join(missing))

        env = os.environ.copy()
        env["HF_HOME"] = os.path.join(os.path.dirname(root), "hf_cache")
        env["HUGGINGFACE_HUB_CACHE"] = env["HF_HOME"]
        env["TRANSFORMERS_OFFLINE"] = "1"
        env["HF_HUB_OFFLINE"] = "1"
        env["PYTHONIOENCODING"] = "utf-8"
        env["PYTHONUNBUFFERED"] = "1"
        # 用绝对路径启动脚本时 py 不会把 cwd 放进 sys.path，woosh 包就找不到
        env["PYTHONPATH"] = os.pathsep.join(
            [root] + ([env["PYTHONPATH"]] if env.get("PYTHONPATH") else []))
        env["PATH"] = os.pathsep.join(
            [os.path.join(os.path.dirname(os.path.dirname(root)), "bin"),
             os.path.dirname(py), env.get("PATH", "")])

        self._proc = subprocess.Popen(
            [py, WORKER],
            cwd=root,                      # 权重配置里是 checkpoints/... 相对路径
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            text=True, encoding="utf-8", errors="replace",
            bufsize=1,
            creationflags=CREATE_NO_WINDOW,
        )
        self._cancelled = False
        threading.Thread(target=self._drain, args=(self._proc,),
                         daemon=True).start()
        hello = self._read_until({"hello", "error"})
        if hello.get("ev") == "error":
            raise SfxError(hello.get("message", "启动失败"),
                           hello.get("traceback", ""), "检查 Woosh 环境是否完整")
        return hello

    def _drain(self, proc):
        """stderr 必须持续读走，否则管道满了子进程会卡死。"""
        for line in proc.stderr:
            line = line.rstrip()
            if not line:
                continue
            self._stderr_tail.append(line)
            if self._on_stderr:
                try:
                    self._on_stderr(line)
                except Exception:
                    pass

    def stop(self):
        proc = self._proc
        self._proc = None
        if proc is None:
            return
        try:
            if proc.poll() is None:
                proc.kill()
            proc.wait(timeout=5)
        except Exception:
            pass
        finally:
            for stream in (proc.stdin, proc.stdout, proc.stderr):
                try:
                    stream.close()
                except Exception:
                    pass

    def cancel(self):
        """硬取消：torch 推理中途没法软中断，直接杀进程。"""
        self._cancelled = True
        self.stop()

    def close(self):
        proc = self._proc
        if proc is not None and proc.poll() is None:
            try:
                self._send({"op": "quit"})
                proc.wait(timeout=3)
            except Exception:
                pass
        self.stop()

    # -- 收发 -----------------------------------------------------------
    def _send(self, obj):
        proc = self._proc
        if proc is None or proc.poll() is not None:
            if self._cancelled:
                raise SfxCancelled()
            raise SfxError("Woosh 子进程已退出",
                           "\n".join(self._stderr_tail), "重新点一次生成即可重启")
        proc.stdin.write(json.dumps(obj, ensure_ascii=False) + "\n")
        proc.stdin.flush()

    def _readline(self):
        proc = self._proc
        if proc is None:
            if self._cancelled:
                raise SfxCancelled()
            raise SfxError("Woosh 子进程已退出", "\n".join(self._stderr_tail))
        try:
            line = proc.stdout.readline()
        except Exception as exc:
            if self._cancelled:
                raise SfxCancelled()
            raise SfxError("读 Woosh 输出失败：%s" % exc)
        if not line:
            if self._cancelled:
                raise SfxCancelled()
            raise SfxError("Woosh 子进程意外退出",
                           "\n".join(list(self._stderr_tail)[-30:]),
                           "看下面的 stderr 摘要")
        try:
            return json.loads(line)
        except Exception:
            return {"ev": "log", "msg": line.strip()}

    def _read_until(self, terminals, on_event=None):
        terminals = set(terminals) | {"error"}
        while True:
            ev = self._readline()
            if on_event is not None:
                on_event(ev)
            if ev.get("ev") in terminals:
                return ev

    def _request(self, payload, terminals, on_event=None):
        with self._lock:
            if not self.alive:
                self.start()
            self._send(payload)
            ev = self._read_until(terminals, on_event)
        if ev.get("ev") == "error":
            raise SfxError(ev.get("message", "未知错误"),
                           ev.get("traceback", ""), self._hint_of(ev))
        return ev

    @staticmethod
    def _hint_of(ev):
        text = ev.get("traceback", "") or ""
        if "out of memory" in text.lower():
            return "显存不够：换极速模型、把数量降到 1，或关掉别的吃显存的程序。"
        if "No such file" in text or "FileNotFoundError" in text:
            return "有文件找不到，检查视频/输出目录路径。"
        return ""

    # -- 业务 -----------------------------------------------------------
    def spec(self, key, device="cuda"):
        entry = catalog.get(key)
        return {"key": key,
                "kind": entry.get("kind", "t2a"),
                "family": entry.get("family", "flow"),
                "checkpoint": catalog.checkpoint_path(key),
                "device": device or "cuda"}

    def load(self, key, device="cuda", on_event=None):
        return self._request({"op": "load", "spec": self.spec(key, device)},
                             {"loaded"}, on_event)

    def generate(self, key, on_event=None, **params):
        device = params.pop("device", "cuda")
        payload = {"op": "gen", "spec": self.spec(key, device)}
        payload.update(params)
        return self._request(payload, {"done"}, on_event)

    def translate(self, text, on_event=None):
        with self._lock:
            if not self.alive:
                self.start()
            self._send({"op": "translate", "text": text})
            ev = self._read_until({"translated", "error"}, on_event)
        if ev.get("ev") == "error":
            raise SfxError(ev.get("message", "翻译失败"))
        return ev.get("text", "")


__all__ = ["SfxBridge", "SfxError", "SfxCancelled"]
