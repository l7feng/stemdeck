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
    source/stemdecktracks.h
    source/stemdeckhost.h
    # 用户可见文案的集中字符串表（当前 zh-CN，en 预留同形结构）。
    source/stemdeckstrings.cpp
    source/stemdeckstrings.h
    source/stemdecktext.cpp
    source/stemdecktext.h
    source/stemdeckstate.cpp
    source/stemdeckstate.h
    # M3：服务接入（发现文件 / JSON 行客户端 / 任务桥）。纯 C++，不引 SDK。
    source/stemdeckjson.cpp
    source/stemdeckjson.h
    source/stemdeckserveinfo.cpp
    source/stemdeckserveinfo.h
    source/stemdeckclient.cpp
    source/stemdeckclient.h
    source/stemdeckjob.cpp
    source/stemdeckjob.h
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
    # 编辑器骨架自绘：Win32 + Direct2D/DirectWrite + 文件夹选择对话框（Shell）；
    # 服务客户端走 Winsock2。
    target_link_libraries (StemDeck PRIVATE user32 gdi32 d2d1 dwrite ole32 shell32 ws2_32)
    target_compile_options (StemDeck PRIVATE /utf-8)
endif ()

# ---------------------------------------------------------------------------
# 无界面单测：状态块编解码 + 取值换算。刻意不链 SDK、不开窗口，
# 所以可以在没有宿主、没有显示器的机器上直接跑（ctest / 直接执行）。
# ---------------------------------------------------------------------------
enable_testing ()

add_executable (stemdeck_state_test
    tests/state_test.cpp
    source/stemdeckstate.cpp
    source/stemdecktext.cpp
)
target_include_directories (stemdeck_state_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/source")
target_compile_features (stemdeck_state_test PRIVATE cxx_std_17)
if (MSVC)
    target_compile_options (stemdeck_state_test PRIVATE /utf-8 /W4)
endif ()
add_test (NAME stemdeck_state_test COMMAND stemdeck_state_test)

# ---------------------------------------------------------------------------
# 无界面单测：严格 JSON（解析／序列化）。与状态块共用 stemdecktext 的 UTF-8 口径。
# ---------------------------------------------------------------------------
add_executable (stemdeck_json_test
    tests/json_test.cpp
    source/stemdeckjson.cpp
    source/stemdecktext.cpp
)
target_include_directories (stemdeck_json_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/source")
target_compile_features (stemdeck_json_test PRIVATE cxx_std_17)
if (MSVC)
    target_compile_options (stemdeck_json_test PRIVATE /utf-8 /W4)
endif ()
add_test (NAME stemdeck_json_test COMMAND stemdeck_json_test)

# ---------------------------------------------------------------------------
# 无界面单测：服务接入（serve.json 发现、JSON 行客户端、任务桥）。
# 用进程内假服务跑回环 socket：不起 Python、不碰用户的服务与 serve.json。
# ---------------------------------------------------------------------------
add_executable (stemdeck_service_test
    tests/service_test.cpp
    tests/fake_server.cpp
    source/stemdeckclient.cpp
    source/stemdeckjob.cpp
    source/stemdeckjson.cpp
    source/stemdeckserveinfo.cpp
    source/stemdeckstate.cpp
    source/stemdeckstrings.cpp
    source/stemdecktext.cpp
)
target_include_directories (stemdeck_service_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
target_compile_features (stemdeck_service_test PRIVATE cxx_std_17)
if (WIN32)
    target_link_libraries (stemdeck_service_test PRIVATE ws2_32)
endif ()
if (MSVC)
    target_compile_options (stemdeck_service_test PRIVATE /utf-8)
endif ()
add_test (NAME stemdeck_service_test COMMAND stemdeck_service_test)

# ---------------------------------------------------------------------------
# 无界面冒烟：加载刚构建的插件二进制，核对参数表与状态往返（不开窗口、不建 IPlugView）。
# 需要 SDK 的 hosting 库来加载 .vst3，所以链 sdk_hosting。
# ---------------------------------------------------------------------------
add_executable (stemdeck_plugin_smoke_test
    tests/plugin_smoke_test.cpp
    source/stemdeckstate.cpp
    source/stemdecktext.cpp
    # SDK 不把这两份源编进库（validator／audiohost 都是各自编一份），这里照样各编一份。
    ${SDK_ROOT}/public.sdk/source/vst/hosting/module_win32.cpp
    ${SDK_ROOT}/public.sdk/source/common/memorystream.cpp
)
target_include_directories (stemdeck_plugin_smoke_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/source")
target_compile_features (stemdeck_plugin_smoke_test PRIVATE cxx_std_17)
target_link_libraries (stemdeck_plugin_smoke_test PRIVATE sdk sdk_hosting)
if (MSVC)
    target_compile_options (stemdeck_plugin_smoke_test PRIVATE /utf-8)
endif ()
add_dependencies (stemdeck_plugin_smoke_test StemDeck)
add_test (NAME stemdeck_plugin_smoke_test
    COMMAND stemdeck_plugin_smoke_test "${CMAKE_BINARY_DIR}/VST3/$<CONFIG>/StemDeck.vst3")
