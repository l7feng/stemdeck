# audio-workbench

音频分离工作台：把三个分离引擎收进同一套后端与界面。

- 影视页（film）：Bandit v2 multi — 对白 / 音乐 / 音效 三轨，48 kHz
- 音乐页（music）：MDX23C-InstVoc HQ — 人声 / 伴奏 两轨，44.1 kHz
- 音乐页（music）：htdemucs_ft — 鼓 / 贝斯 / 其他 / 人声 四轨，44.1 kHz

当前状态：**后端（S1–S2）**。只有命令行，没有界面。

## 目录

```
src/asw/
  fftfix.py       cuFFT 补丁（本机 torch 2.0.1+cu118 在 CUDA 上跑 torch.stft 会 0xC0000005）
  registry.py     models.json 读取与校验
  audio.py        解码 / 重采样 / 写 WAV
  engines/        三个引擎适配器 + 统一接口
  cli.py          命令行入口
models.json       权重与代码路径登记（绝对路径，不复制权重）
```

源码仓只放代码：venv 与权重都在仓库外（`D:/My-Software/AudioWorkbench/`、`D:/My-Software/UVR5/`、`D:/My-Software/BanditV2/`）。

## 运行

```
D:\My-Software\AudioWorkbench\python\python.exe -m asw.cli list
D:\My-Software\AudioWorkbench\python\python.exe -m asw.cli separate 输入.wav --engine bandit --out 输出目录
```

（从本仓根以 `PYTHONPATH=src` 运行，或先 `pip install -e .`。）

`--engine` 取值：`bandit` / `mdx23c` / `demucs`。`--tracks` 可选，逗号分隔，只导出指定轨道。

## 依赖与来源

- torch 2.0.1+cu118、torchaudio 2.0.2+cu118：继承 UVR 的 python39 环境
- demucs 4.0.1：UVR 的 python39 已装
- Bandit 模型定义：`D:/My-Software/BanditV2/bandit-v2`（官方源码，运行时加入 sys.path）
- MDX23C 模型定义：`D:/My-Software/UVR5/app/lib_v5/tfc_tdf_v3.py`

## 已知限制

- cuFFT：本机驱动 572.83 + torch 2.0.1+cu118，`torch.stft`/`fft.rfft` 在 CUDA 上直接崩。`asw.fftfix` 在进程内把 STFT 的 FFT 挪到 CPU，网络主体仍在 GPU；启动时幂等安装，不依赖外部 sitecustomize。
- 输出保持各引擎原生采样率，不静默重采样；界面与日志必须标注。
- 三引擎严格串行，单卡显存没有并行余量。
