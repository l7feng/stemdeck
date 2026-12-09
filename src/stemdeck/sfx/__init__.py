# -*- coding: utf-8 -*-
"""Woosh 音效生成：登记、跨环境客户端与事件协议。

和 engines 的区别：engines 吃混音吐分轨；这里是吃文字/视频吐音效，
模型跑在另一个 Python 环境里，所以走子进程而不是同进程 import。
"""
from . import catalog
from .bridge import SfxBridge, SfxCancelled, SfxError

__all__ = ["catalog", "SfxBridge", "SfxError", "SfxCancelled"]
