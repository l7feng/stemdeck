# StemDeck

分轨台：把三个分离引擎收进同一套后端与界面，另带一个 Woosh 音效生成窗口。

- 影视页（film）：Bandit v2 multi — 对白 / 音乐 / 音效 三轨，48 kHz
- 音乐页（music）：MDX23C-InstVoc HQ — 人声 / 伴奏 两轨，44.1 kHz
- 音乐页（music）：htdemucs_ft — 鼓 / 贝斯 / 其他 / 人声 四轨，44.1 kHz
- 音效生成（独立窗口）：Woosh — 文字 → 音效 5 s、视频 → 音效 8 s，48 kHz 单声道

当前状态：**后端与界面（S1–S3）**；打包交付（S4）未做。

## 产品方向

- **模型中心**：模型可自由下载、按需安装，权重不进安装包；界面里给出模型卡（来源、许可、采样率、轨道数），点一下就下载并校验。
- **多窗口**：影视 / 音乐之外继续加窗口（模型库、批处理、对比试听），窗口只决定任务类型，引擎仍走同一后端。
- **插件形态**：独立版与 VST3／AAX／ARA 2 插件共用同一内核服务，插件与独立版可以互相接通（见知识库项目 96）。

## 目录

```
src/stemdeck/
  fftfix.py       cuFFT 补丁（本机 torch 2.0.1+cu118 在 CUDA 上跑 torch.stft 会 0xC0000005）
  registry.py     models.json 读取与校验
  audio.py        解码 / 重采样 / 写 WAV
  engines/        三个引擎适配器 + 统一接口
  sfx/            Woosh 音效生成：catalog（登记与校验）、bridge（子进程客户端）、
                  worker_main.py（跑在 Woosh 的 py3.12 环境里，收发 JSON 行）
  cli.py          命令行入口（list / separate / gui / sfx）
  gui/            PySide6 界面：app.py 主窗口、sfx.py 音效生成窗口、
                  worker.py 后台线程、idw_theme.py 主题副本
    assets/       app.svg（图标源）、app.ico 与 app.png（生成物）
models.json       权重与代码路径登记（绝对路径，不复制权重；分离引擎在 models，生成为 generators）
tests/            test_core.py 后端单测、gui_smoke.py 分离界面自测、sfx_smoke.py 音效窗口自测
tools/            check-theme-sync.ps1 核对主题副本；make_icon.py 由 SVG 渲染并打包图标
```

源码仓只放代码：venv 与权重都在仓库外（`D:/Apps/stemdeck/app/python/`、`D:/My-Software/UVR5/`、`D:/My-Software/BanditV2/`、`D:/My-Software/Woosh/`）。

## 运行

```
D:\Apps\stemdeck\app\python\Scripts\python.exe -m stemdeck.cli list
D:\Apps\stemdeck\app\python\Scripts\python.exe -m stemdeck.cli separate 输入.wav --engine bandit --out 输出目录
```

（从本仓根以 `PYTHONPATH=src` 运行，或先 `pip install -e .`。）

`--engine` 取值：`bandit` / `mdx23c` / `demucs`。`--tracks` 可选，逗号分隔，只导出指定轨道。

## 界面

```
python -m stemdeck.cli gui                       # 空窗口，拖文件进来
python -m stemdeck.cli gui 输入.wav --out 输出目录 --page film  --model bandit_multi
python -m stemdeck.cli gui 输入.wav --out 输出目录 --page music --model htdemucs_ft
```

- 页面决定可选引擎：影视页只有 Bandit，音乐页有 MDX23C 与 htdemucs_ft。
- 引擎决定输出轨道与采样率，界面显式标注，不静默重采样。
- 支持拖放文件与文件夹；运行中可「停止」，已写出的文件保留，未开始的文件不处理。
- 环境变量：`STEMDECK_AUTOSTART=1` 启动后自动开跑，`STEMDECK_AUTOCLOSE=1` 完成后自动关窗（自动化验证用）。

运行期数据统一在 `D:/Apps/stemdeck/data/`（`serve.json`、`inflight.json`、`serve.log`；可用 `STEMDECK_RUNTIME_DIR` 覆盖），音效生成产物默认落 `D:/Apps/stemdeck/clips/音效生成/`。打包交付（S4）未做，故本次只改默认路径，未生成安装目录。

界面自测（离屏，不抢前台焦点）：

```
$env:QT_QPA_PLATFORM='offscreen'; python tests/gui_smoke.py
$env:QT_QPA_PLATFORM='offscreen'; python tests/sfx_smoke.py        # 加 --live 会真生成一条
```

界面颜色全部来自 `gui/idw_theme.py`（design-system 的 vendored 副本），界面代码里不写色值；副本与源文件是否同步用 `tools/check-theme-sync.ps1` 核对。

## 音效生成（Woosh）

主窗口顶栏「音效生成」开一个单独窗口：左栏写中文描述 → 翻译 → 英文提示词，右栏出结果可试听。

```
python -m stemdeck.cli sfx                                   # 开窗口
python -m stemdeck.cli sfx --model woosh_dflow --prompt "glass breaking on tiles" --batch 2
python -m stemdeck.cli sfx --model woosh_dvflow --video 输入.mp4 --start 3.5
```

- 四个模型：`woosh_flow` / `woosh_dflow`（文字，5 s）、`woosh_vflow` / `woosh_dvflow`（视频，8 s）。`dflow` 是蒸馏版，4 步出结果，实测 0.7 s；`flow` 走流匹配 ODE，细节多、慢一些。
- **为什么不 import**：Woosh 要 py3.12 + torch 2.8+cu128，本仓 venv 是 py3.9 + torch 2.0.1+cu118，同一进程装不下两个 torch。`sfx/bridge.py` 用 Woosh 自己的 `python.exe` 拉一个常驻子进程，stdin/stdout 走 JSON 行；模型只加载一次，换模型才重载。
- 视频模式取 `[start, start+8s]`，同时写出 `.wav` 和带音轨的 `.mp4`（FLAC 音轨，原分辨率）。
- 「停止」是硬取消（torch 推理中途没法软中断），会杀掉子进程，下次生成重新加载模型。

## 图标

`src/stemdeck/gui/assets/app.svg` 是图标源文件（手绘 SVG，色值取自 design-system token：深色圆角方板＋白波形＋蓝色箭头与三条分轨），窗口标题栏与任务栏都用它。改图标只改 SVG，然后重跑：

```
python tools/make_icon.py
```

脚本用 PySide6 的 `QSvgRenderer` 渲染 16/24/32/48/64/128/256 七个尺寸并打包成 `app.ico`（≤64 写 BMP 条目、≥128 写 PNG 条目）与 `app.png` 预览。风格与 daw-tools、sfx-tools、name-craft 等同族图标一致：深黑圆角方板、单一扁平图形、蓝＋白、无渐变无立体。

## 依赖与来源

- torch 2.0.1+cu118、torchaudio 2.0.2+cu118：继承 UVR 的 python39 环境
- demucs 4.0.1：UVR 的 python39 已装
- Bandit 模型定义：`D:/My-Software/BanditV2/bandit-v2`（官方源码，运行时加入 sys.path）
- MDX23C 模型定义：`D:/My-Software/UVR5/app/lib_v5/tfc_tdf_v3.py`
- Woosh 音效生成：`D:/My-Software/Woosh/`（目录联接 → `E:/My-Software/Woosh`；WinPython 3.12 + torch 2.8.0+cu128，权重在 `Woosh/checkpoints/`，模型缓存锁定在 `Woosh/hf_cache/`）。代码 MIT、权重 CC-BY-NC 4.0，**不能商用**。

## 已知限制

- cuFFT：本机驱动 572.83 + torch 2.0.1+cu118，`torch.stft`/`fft.rfft` 在 CUDA 上直接崩。`stemdeck.fftfix` 在进程内把 STFT 的 FFT 挪到 CPU，网络主体仍在 GPU；启动时幂等安装，不依赖外部 sitecustomize。
- 输出保持各引擎原生采样率，不静默重采样；界面与日志必须标注。
- 三引擎严格串行，单卡显存没有并行余量。
- Woosh 输出时长由模型定死（文字 5 s、视频 8 s），不能拉长；要更长的音效只能多生成几条再接。
- 分离运行中会锁住「音效生成」按钮，避免两套模型同时抢 16 GB 显存。
