# -*- coding: utf-8 -*-
"""权重与第三方代码路径登记。

只读 models.json：校验文件存在，不复制权重。
"""
import json
import os

_HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PATH = os.path.abspath(os.path.join(_HERE, "..", "..", "models.json"))


class RegistryError(RuntimeError):
    pass


def load(path=None):
    path = path or DEFAULT_PATH
    if not os.path.isfile(path):
        raise RegistryError("找不到模型登记文件：%s" % path)
    with open(path, "r", encoding="utf-8") as fh:
        data = json.load(fh)
    return data


def models(data=None):
    data = data or load()
    return data.get("models", {})


def roots(data=None):
    data = data or load()
    return data.get("engine_roots", {})


def check(model_id, data=None):
    """校验单个模型的登记是否可用，返回缺失项列表（空＝可用）。"""
    data = data or load()
    entry = models(data).get(model_id)
    missing = []
    if not entry:
        return ["未登记模型：%s" % model_id]

    engine = entry.get("engine")
    if engine in ("bandit", "mdx23c"):
        weights = entry.get("weights", "")
        if not os.path.isfile(weights):
            missing.append("权重不存在：%s" % weights)
    if engine == "demucs":
        repo = entry.get("repo", "")
        if not os.path.isdir(repo):
            missing.append("模型目录不存在：%s" % repo)

    if engine == "mdx23c" and not os.path.isfile(entry.get("config", "")):
        missing.append("配置不存在：%s" % entry.get("config", ""))

    r = roots(data)
    if engine == "bandit" and not os.path.isdir(r.get("bandit_code", "")):
        missing.append("Bandit 源码不存在：%s" % r.get("bandit_code", ""))
    if engine == "mdx23c" and not os.path.isfile(
            os.path.join(r.get("uvr_app", ""), "lib_v5", "tfc_tdf_v3.py")):
        missing.append("UVR lib_v5 不存在：%s" % r.get("uvr_app", ""))
    return missing
