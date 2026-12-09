# 第三方组件与许可记录

本目录（`plugins/vst3`）是 StemDeck 的 VST3 外壳子工程。这里只记录用到的第三方组件、版本、来源与许可。
**仓库内不含任何第三方源码**：SDK 通过固定版本脚本拉取到本机专用工具目录，不进 git。

## 1. VST3 SDK

| 项目 | 内容 |
|---|---|
| 组件 | VST3 SDK（Steinberg Media Technologies GmbH） |
| 用途 | 编译 `StemDeck.vst3` 外壳：插件工厂、参数、状态、编辑器视图、宿主侧 validator |
| 版本 | `v3.8.1_build_84` |
| commit | `3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96` |
| 来源 | <https://github.com/steinbergmedia/vst3sdk>（tag `v3.8.1_build_84`） |
| 许可 | MIT，见 SDK 根目录 `LICENSE.txt`（Copyright (c) 2026, Steinberg Media Technologies GmbH） |
| 附加条款 | SDK 根目录 `VST3_Usage_Guidelines.pdf`（VST3 名称/商标的使用规范，发布前需人工复核） |
| 本机位置 | `D:\My-Software\VST3-SDK\v3.8.1_build_84`（专用工具目录，**不进 git**） |
| 体积 | 约 38 MB（含子模块） |

### 使用的子模块（仅这四个）

| 子模块 | commit |
|---|---|
| `base` | `fcf9da0bd27a16f7f03773a3a39822f28f5c8477` |
| `cmake` | `054c9143cbb8d47fc4694e473f2ee3b4d951a8f5` |
| `pluginterfaces` | `4f547e8e102b47de4a8b8aaf343c73b700786372` |
| `public.sdk` | `586dc5e6c8012c3e4b01c79389375cbe96bdb1da` |

未拉取：`doc`、`tutorials`、`vstgui4`。本外壳是 VST3 SDK 直写（Win32 自绘视图），不启用 VSTGUI，也不需要示例与文档。

### 拉取方式

```bash
bash plugins/vst3/tools/fetch_vst3sdk.sh            # 默认落到 D:/My-Software/VST3-SDK/v3.8.1_build_84
# 或指定目录 / 代理：
STEMDECK_VST3_SDK_DIR=D:/somewhere/vst3sdk STEMDECK_PROXY=http://127.0.0.1:7897 \
  bash plugins/vst3/tools/fetch_vst3sdk.sh
```

脚本行为：按 tag `v3.8.1_build_84` 浅克隆 → 只初始化上面四个子模块 → 逐个核对 commit 与 `LICENSE.txt` / `VST3_Usage_Guidelines.pdf` 是否齐全 → 全部通过才在 SDK 目录写一份 `STEMDECK_SOURCE.txt` 来源记录；任何一项不符即报错退出（不做静默兜底）。
代理只通过 `git -c http.proxy=...` 作用于本次调用，不写入任何 git 配置。

### 为什么 SDK 不进仓库

- 体积约 38 MB 且自带 7 个 git 子模块，vendoring 会把仓库撑大并让更新/审计都变重。
- 许可与商标使用规范由 Steinberg 单独发布（`LICENSE.txt` + `VST3_Usage_Guidelines.pdf`），随仓库复制容易过期；固定版本 + 拉取脚本 + 本记录更可控。
- 工程只在编译期引用 SDK（`add_subdirectory` + `target_link_libraries(... sdk)`），运行期不依赖仓库外的 SDK 副本。

## 2. ARA SDK

| 项目 | 内容 |
|---|---|
| 组件 | ARA SDK / ARA Library（Celemony Software GmbH） |
| 用途 | 让 `StemDeck.vst3` 同时暴露 ARA 2 能力：主工厂、文档控制器、音频源读取、播放渲染器 |
| 版本 | `releases/2.3.0` |
| commit | `0005c532bb03eb210e7bb490329fc6d7ba1792c7` |
| 来源 | <https://github.com/Celemony/ARA_SDK>（tag `releases/2.3.0`） |
| 许可 | Apache License 2.0，见 `ARA_API/LICENSE.txt`、`ARA_Library/LICENSE.txt` |
| 本机位置 | `D:\My-Software\ARA_SDK\2.3.0`（专用工具目录，**不进 git**） |
| 体积 | 约 10 MB（仅 ARA_API + ARA_Library 两个子模块） |

### 使用的子模块（仅这两个）

| 子模块 | commit |
|---|---|
| `ARA_API` | `65ec5c43b943a48cb5446f448a0492db6af8534b` |
| `ARA_Library` | `d18a6a5e489816316be84a9de0eaf7307bc1abe4` |

未拉取：`ARA_Examples`。示例只在实现时对照过（TestPlugIn 的文档控制器／音频源／渲染器写法），不进构建。

### 拉取方式

```bash
bash plugins/vst3/tools/fetch_ara_sdk.sh            # 默认落到 D:/My-Software/ARA_SDK/2.3.0
# 或指定目录 / 代理：
STEMDECK_ARA_SDK_DIR=D:/somewhere/ARA_SDK STEMDECK_PROXY=http://127.0.0.1:7897 \
  bash plugins/vst3/tools/fetch_ara_sdk.sh
```

脚本行为：按 tag `releases/2.3.0` 浅克隆 → 只初始化 `ARA_API` / `ARA_Library` → 逐个核对 commit 与许可／构建文件是否齐全 → 全部通过才写 `STEMDECK_SOURCE.txt`；任何一项不符即报错退出。

### 构建接线

- `CMakeLists.txt` 用 `-DARA_SDK_ROOT=<路径>`（或环境变量 `ARA_SDK_ROOT`）定位 SDK；
- `add_subdirectory(${ARA_SDK_ROOT}/ARA_Library ...)` 构建静态库 `ARA_PlugIn_Library`，插件目标链接它；
- VST3 工厂在音频组件之外额外注册 `ARA Main Factory Class` 组件（`source/stemdeckfactory.cpp`），
  普通 VST3 宿主忽略该组件，validator 也只测 `Audio Module Class`，因此 47/47 不受影响。

## 3. 未使用的组件

- **JUCE**：不引入。本外壳按裁决用 VST3 SDK 直写。
- **VSTGUI**：不引入。编辑器视图为 Win32 子窗口自绘（`source/stemdeckview.cpp`）。

## 4. 许可相关的人工事项（不由代码处理）

- VST3 / ARA 名称与商标合规、AAX/Avid/PACE 相关许可：属于人工确认事项，代码侧不做任何假设。
- 对外分发 `StemDeck.vst3` 前，需人工确认 `VST3_Usage_Guidelines.pdf` 的署名与命名要求已满足。
