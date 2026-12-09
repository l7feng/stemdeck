cmake_minimum_required (VERSION 3.25.0)

project (stemdeck-vst3
    VERSION 0.1.0
    DESCRIPTION "StemDeck VST3 shell"
    LANGUAGES CXX
)

# ---------------------------------------------------------------------------
# VST3 SDK 位置。SDK 不进仓库（体积大、许可另记），用 -DVST3_SDK_ROOT=... 或环境变量
# VST3_SDK_ROOT 指过去；固定版本与拉取方式见 tools/fetch_vst3sdk.sh 与 THIRD_PARTY.md。
# ---------------------------------------------------------------------------
set (VST3_SDK_ROOT "" CACHE PATH "Path to the VST3 SDK root (pinned: v3.8.1_build_84)")
if (NOT VST3_SDK_ROOT AND DEFINED ENV{VST3_SDK_ROOT})
    set (VST3_SDK_ROOT "$ENV{VST3_SDK_ROOT}")
endif ()
if (NOT EXISTS "${VST3_SDK_ROOT}/CMakeLists.txt")
    message (FATAL_ERROR
        "[StemDeck] 找不到 VST3 SDK：'${VST3_SDK_ROOT}'\n"
        "  先跑 plugins/vst3/tools/fetch_vst3sdk.sh，或用 -DVST3_SDK_ROOT=<路径> 指定。")
endif ()

# 只用 SDK 的库与工具：不建它的示例插件；界面按裁决自绘 Win32＋Direct2D，不用 VSTGUI。
set (SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set (SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
set (SMTG_ENABLE_VST3_HOSTING_EXAMPLES ON CACHE BOOL "" FORCE) # validator：无宿主冒烟用
# SDK 默认（DEF_OPT_LINK=ON）会在 post-build 往系统 VST3 目录建符号链接，Windows 上是
# 「cmake -E rm -rf 目标」再 create_symlink——那会把稳定安装目录整个删掉、换成指向 build 的链接。
# 安装只走 tools/install_vst3.sh（复制真实目录），所以这里关掉。
set (SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)

add_subdirectory ("${VST3_SDK_ROOT}" "${CMAKE_BINARY_DIR}/vstsdk")

# SDK 的 CMakeLists 在它自己的目录作用域里设了这几个变量；我们在本目录建插件目标，
# 必须自己再设一遍——否则 dllmain.cpp 不会被加进目标，链接期会缺 moduleHandle。
list (APPEND CMAKE_MODULE_PATH "${VST3_SDK_ROOT}/cmake/modules")
set (SDK_ROOT "${VST3_SDK_ROOT}")
set (public_sdk_SOURCE_DIR "${SDK_ROOT}/public.sdk")
set (pluginterfaces_SOURCE_DIR "${SDK_ROOT}/pluginterfaces")

set (stemdeck_sources
    source/stemdeckeffect.cpp
    source/stemdeckeffect.h
    source/stemdeckview.cpp
    source/stemdeckview.h
    source/stemdeckparamids.h
    source/stemdeckfactory.cpp
    source/version.h
    # 单组件基类不在 SDK 的 sdk 库里（只有示例插件自己编它），得由本目标自己编。
    ${SDK_ROOT}/public.sdk/source/vst/vstsinglecomponenteffect.cpp
    ${SDK_ROOT}/public.sdk/source/vst/vstsinglecomponenteffect.h
)

smtg_add_vst3plugin (StemDeck ${stemdeck_sources})

target_compile_features (StemDeck PUBLIC cxx_std_17)
target_link_libraries (StemDeck PRIVATE sdk)

if (WIN32)
    target_link_libraries (StemDeck PRIVATE user32 gdi32)
    target_compile_options (StemDeck PRIVATE /utf-8)
endif ()
