# 变更记录

## 0.1.1 — 2026-12-15 运行数据根迁到 `D:\Apps\stemdeck`

- `proto.py::runtime_dir()` 默认值由 `D:\stemdeck\data` 改为 `D:\Apps\stemdeck\data`（`STEMDECK_RUNTIME_DIR` 仍可覆盖，单测隔离继续用该变量）；`serve.json`、`inflight.json`、`serve.log` 随新根走。
- `gui/sfx.py` 的音效生成产物默认落点由 `D:\stemdeck\clips\音效生成` 改为 `D:\Apps\stemdeck\clips\音效生成`。
- 无数据迁移：迁移前 `D:\stemdeck` 不存在（`%LOCALAPPDATA%\StemDeck` 也不存在），运行期目录尚未落盘；首次启动会在新根下自动创建。
- 无打包产物变更：S4 打包交付仍未做，本工具以源码方式由 `D:\My-Software\StemDeck\launch.pyw` 启动，版本号 `pyproject.toml` 0.1.0 → 0.1.1。