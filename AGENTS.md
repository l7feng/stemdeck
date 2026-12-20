# AGENTS.md — StemDeck 协作约定

本文件给后续接手的人/Agent 使用，只写现状与硬约束；面向使用者的口径见 [`README.md`](README.md)。

分轨台：把 Bandit v2 multi（影视三轨）、MDX23C-InstVoc HQ、htdemucs_ft（音乐）三个分离引擎收进同一套后端与 PySide6 界面，另带 Woosh 音效生成窗口。Python 3.9 + torch 2.0.1+cu118，源码仓只放代码，venv 与权重都在仓外。当前版本 `0.1.1`（`pyproject.toml`）。

## 目录职责

- `src/stemdeck/`：主包。`cli.py`（`list` / `separate` / `gui` / `sfx` 子命令）、`proto.py`（运行期目录与协议常量）、`serve.py` + `client.py` + `worker.py`（本机服务、客户端与后台线程）、`registry.py`（读 `models.json` 并校验）、`audio.py`（解码 / 重采样 / 写 WAV）、`catalog.py`、`fftfix.py`（cuFFT 补丁）。
- `src/stemdeck/engines/`：三个引擎适配器与统一接口（`base.py`、`bandit.py`、`mdx23c.py`、`demucs_ft.py`）。
- `src/stemdeck/gui/`：PySide6 界面——`app.py` 主窗口、`sfx.py` 音效生成窗口、`worker.py` 后台线程、`idw_theme.py`（design-system 的 vendored 主题副本）、`assets/`（`app.svg` 源 + `app.ico` / `app.png` 生成物）。
- `src/stemdeck/sfx/`：Woosh 接入——`catalog.py`（登记与校验）、`bridge.py`（子进程客户端）、`worker_main.py`（跑在 Woosh 的 py3.12 环境里，收发 JSON 行）。
- `src/asw/cli.py`：早期命令行入口（历史残留，仍在包内）。
- `plugins/vst3/`：独立的 VST3/ARA 插件工程（`CMakeLists.txt`、`source/`、`tests/`、`tools/fetch_*sdk.sh`、`THIRD_PARTY.md`），与 Python 主包分开构建；VST3 SDK 与 ARA SDK 不进仓库，用 `-DVST3_SDK_ROOT=` / `-DARA_SDK_ROOT=` 指过去。
- `tests/`：`test_core.py`（后端单测）、`test_serve.py`（服务与协议）、`gui_smoke.py`（离屏界面自测）、`sfx_smoke.py`（音效窗口自测）。
- `tools/`：`check-theme-sync.ps1`（核对主题副本与 design-system 是否同步）、`make_icon.py`（由 SVG 渲染并打包 `app.ico`）。
- `models.json`：权重与第三方代码路径登记（绝对路径、不复制权重）；`docs/S1-服务与协议.md`：服务与协议说明。
- `Temp/`：一次性产物（忽略，仅 `.gitkeep`）。`out/`、`*.wav`、`build/`、`dist/` 为忽略项。

## 命名

- 仓名与包名 `stemdeck`；产品名 `StemDeck`；插件工程名 `stemdeck-vst3`。
- 启动器在仓外：`D:\Apps\stemdeck\app\launch.pyw`（把本仓 `src` 挂进 `sys.path` 后开 GUI），备用入口 `D:\Apps\stemdeck\app\启动 StemDeck.bat`。
- 没有 exe 与安装包；版本号只写在 `pyproject.toml`。
- 主分支 `main`，无发版标签。
- 运行时数据根固定 `D:\Apps\stemdeck\`，`serve.json` 等文件名不改。

## 分支与提交信息

- trunk-based：直接提交 `main`；一次提交只含一个完整目的，可单独回滚。
- 提交信息 `<type>: <主题>`（现用 `chore` / `feat` / `fix`），主题用中文；格式化/搬文件不与功能混提。
- 远端为 `origin` → `https://github.com/l7feng/stemdeck.git`。**未获用户授权不 push、不改写历史、不 force push**。

## 开发与运行

- Python 环境（本机实况）：`D:\Apps\stemdeck\app\python\Scripts\python.exe`（Python 3.9.13，torch 2.0.1+cu118 / torchaudio 2.0.2+cu118），venv 与权重都不在仓内。
- 运行方式：从仓根以 `PYTHONPATH=src` 运行，或先 `pip install -e .`：
  ```powershell
  D:\Apps\stemdeck\app\python\Scripts\python.exe -m stemdeck.cli list
  D:\Apps\stemdeck\app\python\Scripts\python.exe -m stemdeck.cli separate 输入.wav --engine bandit --out 输出目录
  D:\Apps\stemdeck\app\python\Scripts\python.exe -m stemdeck.cli gui 输入.wav --out 输出目录 --page film --model bandit_multi
  ```
- 外部依赖路径写在 `models.json`（`engine_roots` / `models` / `generators`）：`D:/My-Software/BanditV2`、`D:/My-Software/UVR5/app` 当前存在；`D:/My-Software/Woosh` 是指向 `E:/My-Software/Woosh` 的目录联接，音效生成（`sfx`）子进程可用。
- cuFFT 限制：本机驱动 + torch 2.0.1+cu118 在 CUDA 上跑 `torch.stft` 会崩，`stemdeck.fftfix` 在进程内把 STFT 的 FFT 挪到 CPU（网络主体仍在 GPU），启动时幂等安装。
- 界面自测（离屏，不抢前台焦点）：
  ```powershell
  $env:QT_QPA_PLATFORM='offscreen'; D:\Apps\stemdeck\app\python\Scripts\python.exe tests\gui_smoke.py
  $env:QT_QPA_PLATFORM='offscreen'; D:\Apps\stemdeck\app\python\Scripts\python.exe tests\sfx_smoke.py   # 加 --live 会真生成一条
  ```
- 三引擎严格串行（单卡显存没有并行余量）；分离运行中界面会锁住「音效生成」按钮。
- 同机协作：不自动开 GUI、不抢前台与键鼠、不结束用户正在运行的分离任务；必须目视确认的界面项写进回报待办。

## 构建与打包

- 主程序**不适用**：交付形态是源码 + 仓外 venv（S4 打包交付未做），没有 PyInstaller spec、没有 exe 与安装包。
- `plugins/vst3/` 有独立 CMake 工程，需先跑 `plugins/vst3/tools/fetch_vst3sdk.sh` / `fetch_ara_sdk.sh` 或用 `-DVST3_SDK_ROOT=` / `-DARA_SDK_ROOT=` 指定 SDK 路径，构建目录 `plugins/vst3/build/`（忽略、不入库）；安装只走 `tools/install_vst3.sh`（复制真实目录，不建符号链接）。
- 插件构建本次**未执行**（需 VST3 SDK 与 ARA SDK 两套外部 SDK 就位，且是全量编译），不作通过结论。

## 版本与发版

- 版本号只有一处：`pyproject.toml` 的 `version`（现 `0.1.1`）；没有 `VERSION` 文件，没有 tag，没有发版脚本。
- 交付口径：以源码方式由 `D:\Apps\stemdeck\app\launch.pyw` 启动；升版只改 `pyproject.toml` 并在 `CHANGELOG.md` 记一条，不重建安装包。
- `CHANGELOG.md` 顶部为最新版本小节（`## 0.1.1 — …`），按版本倒序。
- 没有校验和文件与自动更新链路。

## 运行数据落点

- 运行期目录 `D:\Apps\stemdeck\data\`（`src/stemdeck/proto.py::runtime_dir`，`STEMDECK_RUNTIME_DIR` 可覆盖）：`serve.json`、`inflight.json`、`serve.log`。
- 音效生成产物默认落 `D:\Apps\stemdeck\clips\音效生成\`。
- 权重、模型代码与 venv 都在仓外（`D:\My-Software\BanditV2`、`D:\My-Software\UVR5`、`D:\Apps\stemdeck\app\python`），`models.json` 只登记路径、不复制权重。
- 源码仓内不落运行数据与音频产物（`*.wav`、`out/` 已忽略）。

## 禁止进仓与禁止改动

- 禁止进仓（`.gitignore` 已覆盖）：`__pycache__/`、`*.py[cod]`、`*.egg-info/`、`build/`、`dist/`、`.venv/`、`out/`、`*.wav`、`*.log`、`Temp/*`。
- 补充：`plugins/vst3/build/`、外部 SDK 目录、权重与本机 venv 一律不进仓。
- 不手改：`src/stemdeck/gui/assets/app.ico`、`app.png`（由 `tools/make_icon.py` 从 `app.svg` 生成）、`src/stemdeck/gui/idw_theme.py`（design-system 的副本，改色先改 design-system 再同步）。
- `models.json` 只改路径与登记项，不改 `_note` 说明的语义；换机时必须核对路径是否存在。
- 判据：一条路径能否进仓，看它能否由仓库内容确定性重建。

## 常用命令

- 测试：`D:\Apps\stemdeck\app\python\Scripts\python.exe -m pytest tests -q`；当前基线：84 passed, 0 failed（约 45 秒）。
- 界面离屏自测：`$env:QT_QPA_PLATFORM='offscreen'; …\python.exe tests\gui_smoke.py`、`…\python.exe tests\sfx_smoke.py`（`--live` 会真实生成一条，需要 Woosh 环境）。
- 引擎登记检查：`…\python.exe -m stemdeck.cli list`。
- 主题同步核对：`powershell -ExecutionPolicy Bypass -File tools\check-theme-sync.ps1`。
- 图标重生成：`…\python.exe tools\make_icon.py`（输出 `src/stemdeck/gui/assets/app.ico` 与 `app.png`）。
- 收尾：清掉 `Temp/`、`out/` 与测试产生的 `*.wav`、日志，仓库内不留运行数据。
