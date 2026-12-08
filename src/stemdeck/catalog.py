# -*- coding: utf-8 -*-
"""模型清单（不导入 torch）。

服务端进程刻意不加载 torch —— 模型列表、轨道中文名、引擎默认模型都从这里取。
与 engines.describe() 的口径由 tests/test_core.py 逐字段比对，防止两处漂移。
界面显示名（对白（Speech））也在这里统一：显示层首字母大写，数据层 key 全小写。
"""
from . import registry

PAGE_TITLES = {"film": "影视", "music": "音乐"}

# 引擎 → 默认模型 id（同引擎多模型时用 --model 指定）
DEFAULT_MODEL = {
    "bandit": "bandit_multi",
    "mdx23c": "mdx23c_instvoc_hq",
    "demucs": "htdemucs_ft",
}

TRACK_LABELS = {
    "speech": "对白",
    "music": "音乐",
    "sfx": "音效",
    "vocals": "人声",
    "instrumental": "伴奏",
    "drums": "鼓",
    "bass": "贝斯",
    "other": "其他",
}


def resolve(model_id=None, engine=None):
    if model_id:
        return model_id
    if engine:
        if engine not in DEFAULT_MODEL:
            raise KeyError("未知引擎：%s" % engine)
        return DEFAULT_MODEL[engine]
    raise ValueError("需要 model_id 或 engine")


def label_of(key):
    return TRACK_LABELS.get(key, key)


def display_of(key):
    """界面用：中文（英文首字母大写）。key 与输出文件名不受影响。"""
    return "%s（%s）" % (label_of(key), str(key).capitalize())


def describe(data=None):
    """给 CLI / 界面 / 服务端用的清单。"""
    data = data or registry.load()
    rows = []
    for model_id, entry in registry.models(data).items():
        keys = [str(k) for k in entry.get("tracks", [])]
        rows.append({
            "id": model_id,
            "engine": entry["engine"],
            "title": entry.get("title", model_id),
            "page": PAGE_TITLES.get(entry.get("page", ""), entry.get("page", "")),
            "sample_rate": entry.get("sample_rate"),
            "tracks": ["%s(%s)" % (k, label_of(k)) for k in keys],
            "keys": keys,
            "display": [display_of(k) for k in keys],
            "missing": registry.check(model_id, data),
        })
    return rows


__all__ = ["PAGE_TITLES", "DEFAULT_MODEL", "TRACK_LABELS", "resolve", "label_of",
           "display_of", "describe"]
