# -*- coding: utf-8 -*-
"""Woosh 生成模型的登记与可用性校验（不导入 torch）。

Woosh 与分离引擎不是一类东西：它吃文字或视频，吐音效，没有「输入混音」。
所以登记在 models.json 的 generators 段，不进 engines。
"""
import os

from .. import registry

# 生成模式：文本→音效 / 视频→音效
KINDS = {"t2a": "文本 → 音效", "v2a": "视频 → 音效"}


def repo(data=None):
    data = data or registry.load()
    return registry.roots(data).get("woosh_repo", "")


def python_exe(data=None):
    data = data or registry.load()
    return registry.roots(data).get("woosh_python", "")


def models(data=None):
    data = data or registry.load()
    raw = data.get("generators", {})
    # 下划线开头的是说明字段，不是模型
    return {k: v for k, v in raw.items() if not str(k).startswith("_")}


def get(key, data=None):
    entry = models(data).get(key)
    if not entry:
        raise KeyError("未登记生成模型：%s" % key)
    return entry


def checkpoint_path(key, data=None):
    """权重目录（绝对路径）。"""
    entry = get(key, data)
    return os.path.join(repo(data), entry.get("checkpoint", ""))


def check(key, data=None):
    """返回缺失项列表（空＝可用）。"""
    data = data or registry.load()
    entry = models(data).get(key)
    if not entry:
        return ["未登记生成模型：%s" % key]
    missing = []
    py = python_exe(data)
    if not os.path.isfile(py):
        missing.append("Woosh 解释器不存在：%s" % py)
    root = repo(data)
    if not os.path.isdir(root):
        missing.append("Woosh 源码目录不存在：%s" % root)
        return missing
    ckpt = os.path.join(root, entry.get("checkpoint", ""))
    if not os.path.isdir(ckpt):
        missing.append("权重目录不存在：%s" % ckpt)
        return missing
    if not os.path.isfile(os.path.join(ckpt, "config.yaml")):
        missing.append("缺少 config.yaml：%s" % ckpt)
    if not any(f.startswith("weights") and f.endswith(".safetensors")
               for f in os.listdir(ckpt)):
        missing.append("缺少 weights*.safetensors：%s" % ckpt)
    return missing


def by_kind(kind, data=None):
    return [k for k, v in models(data).items() if v.get("kind") == kind]


def describe(data=None):
    rows = []
    for key, entry in models(data).items():
        rows.append({
            "id": key,
            "title": entry.get("title", key),
            "kind": entry.get("kind", ""),
            "kind_label": KINDS.get(entry.get("kind", ""), entry.get("kind", "")),
            "family": entry.get("family", ""),
            "checkpoint": checkpoint_path(key, data),
            "sample_rate": entry.get("sample_rate", 48000),
            "seconds": entry.get("seconds"),
            "missing": check(key, data),
        })
    return rows


__all__ = ["KINDS", "repo", "python_exe", "models", "get", "checkpoint_path",
           "check", "by_kind", "describe"]
