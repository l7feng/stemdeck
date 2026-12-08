# -*- coding: utf-8 -*-
"""引擎工厂与清单。"""
from .bandit import BanditEngine
from .base import Cancelled, Engine, Track
from .demucs_ft import DemucsEngine
from .mdx23c import MDX23CEngine

ENGINE_CLASSES = {
    "bandit": BanditEngine,
    "mdx23c": MDX23CEngine,
    "demucs": DemucsEngine,
}

PAGE_TITLES = {"film": "影视", "music": "音乐"}

# 引擎 → 默认模型 id（同引擎多模型时用 --model 指定）
DEFAULT_MODEL = {
    "bandit": "bandit_multi",
    "mdx23c": "mdx23c_instvoc_hq",
    "demucs": "htdemucs_ft",
}


def build(model_id, data=None):
    from .. import registry

    data = data or registry.load()
    entry = registry.models(data).get(model_id)
    if not entry:
        raise KeyError("未登记模型：%s" % model_id)
    cls = ENGINE_CLASSES.get(entry["engine"])
    if not cls:
        raise KeyError("未实现引擎：%s" % entry["engine"])
    return cls(entry, registry.roots(data))


def resolve(model_id=None, engine=None, data=None):
    if model_id:
        return model_id
    if engine:
        if engine not in DEFAULT_MODEL:
            raise KeyError("未知引擎：%s" % engine)
        return DEFAULT_MODEL[engine]
    raise ValueError("需要 model_id 或 engine")


def describe(data=None):
    """给 CLI / 界面用的清单。"""
    from .. import registry

    data = data or registry.load()
    rows = []
    for model_id, entry in registry.models(data).items():
        cls = ENGINE_CLASSES.get(entry["engine"])
        tracks = entry.get("tracks", [])
        labels = []
        if cls:
            labels = ["%s(%s)" % (t.key, t.label) for t in cls.tracks]
        rows.append({
            "id": model_id,
            "engine": entry["engine"],
            "title": entry.get("title", model_id),
            "page": PAGE_TITLES.get(entry.get("page", ""), entry.get("page", "")),
            "sample_rate": entry.get("sample_rate"),
            "tracks": labels or tracks,
            "missing": registry.check(model_id, data),
        })
    return rows


__all__ = ["Engine", "Track", "Cancelled", "build", "resolve", "describe",
           "ENGINE_CLASSES", "DEFAULT_MODEL", "PAGE_TITLES"]
