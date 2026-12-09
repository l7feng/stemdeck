#!/usr/bin/env bash
# StemDeck S2 —— build → install 一步到位。
#
# 构建 StemDeck.vst3（Release/x64），跑一遍 SDK validator 冒烟，然后把 bundle
# **复制**到稳定安装目录：%LOCALAPPDATA%\Programs\Common\VST3\StemDeck.vst3
# （真实目录，不是符号链接）。安装目录与 build 目录完全独立，build 可随时删除。
#
# 用法：
#   bash plugins/vst3/tools/install_vst3.sh
#
# 环境变量（都可省略）：
#   STEMDECK_VST3_SDK_DIR      VST3 SDK 根目录（默认 D:/My-Software/VST3-SDK/v3.8.1_build_84）
#   STEMDECK_ARA_SDK_DIR       ARA SDK 根目录（默认 D:/My-Software/ARA_SDK/2.3.0）
#   STEMDECK_VST3_BUILD_DIR    构建目录（默认 plugins/vst3/build）
#   STEMDECK_VST3_INSTALL_DIR  安装父目录（默认 %LOCALAPPDATA%/Programs/Common/VST3）
#   STEMDECK_VST3_GENERATOR    CMake 生成器（默认 "Visual Studio 17 2022"）
#   STEMDECK_VST3_ARCH         平台（默认 x64）
#   STEMDECK_VST3_CONFIG       配置（默认 Release）
#   STEMDECK_CMAKE             cmake 可执行文件路径（默认用 VS BuildTools 自带那份，否则用 PATH 里的 cmake）
#   STEMDECK_SKIP_VALIDATOR=1  跳过 validator 冒烟（默认会跑；validator 失败则不安装）
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PLUGIN_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

SDK_ROOT="${STEMDECK_VST3_SDK_DIR:-D:/My-Software/VST3-SDK/v3.8.1_build_84}"
ARA_SDK_ROOT="${STEMDECK_ARA_SDK_DIR:-D:/My-Software/ARA_SDK/2.3.0}"
BUILD_DIR="${STEMDECK_VST3_BUILD_DIR:-${PLUGIN_DIR}/build}"
GENERATOR="${STEMDECK_VST3_GENERATOR:-Visual Studio 17 2022}"
ARCH="${STEMDECK_VST3_ARCH:-x64}"
CONFIG="${STEMDECK_VST3_CONFIG:-Release}"

if [ -n "${STEMDECK_VST3_INSTALL_DIR:-}" ]; then
  INSTALL_PARENT="${STEMDECK_VST3_INSTALL_DIR}"
else
  LOCALAPPDATA_UNIX="$(cygpath -u "${LOCALAPPDATA:-${USERPROFILE}/AppData/Local}")"
  INSTALL_PARENT="${LOCALAPPDATA_UNIX}/Programs/Common/VST3"
fi
DEST="${INSTALL_PARENT}/StemDeck.vst3"

CMAKE="${STEMDECK_CMAKE:-}"
if [ -z "${CMAKE}" ]; then
  VS_CMAKE="C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"
  if [ -x "${VS_CMAKE}" ]; then
    CMAKE="${VS_CMAKE}"
  else
    CMAKE="cmake"
  fi
fi

echo "[StemDeck] SDK ：${SDK_ROOT}"
echo "[StemDeck] ARA ：${ARA_SDK_ROOT}"
echo "[StemDeck] 构建：${BUILD_DIR}（${GENERATOR} / ${ARCH} / ${CONFIG}）"
echo "[StemDeck] 安装：${DEST}"

if [ ! -f "${SDK_ROOT}/CMakeLists.txt" ]; then
  echo "[StemDeck] 找不到 VST3 SDK：${SDK_ROOT}" >&2
  echo "            先跑：bash plugins/vst3/tools/fetch_vst3sdk.sh" >&2
  exit 1
fi
if [ ! -f "${ARA_SDK_ROOT}/ARA_Library/CMakeLists.txt" ]; then
  echo "[StemDeck] 找不到 ARA SDK：${ARA_SDK_ROOT}" >&2
  echo "            先跑：bash plugins/vst3/tools/fetch_ara_sdk.sh" >&2
  exit 1
fi

# ---- build ----
"${CMAKE}" -S "${PLUGIN_DIR}" -B "${BUILD_DIR}" -G "${GENERATOR}" -A "${ARCH}" -DVST3_SDK_ROOT="${SDK_ROOT}" -DARA_SDK_ROOT="${ARA_SDK_ROOT}"
"${CMAKE}" --build "${BUILD_DIR}" --config "${CONFIG}" --target StemDeck

BUNDLE="${BUILD_DIR}/VST3/${CONFIG}/StemDeck.vst3"
DLL="${BUNDLE}/Contents/x86_64-win/StemDeck.vst3"
if [ ! -f "${DLL}" ]; then
  echo "[StemDeck] 构建产物缺失：${DLL}" >&2
  exit 1
fi

# ---- validator 冒烟（失败就不安装，避免把坏插件放进宿主目录）----
if [ "${STEMDECK_SKIP_VALIDATOR:-0}" != "1" ]; then
  VALIDATOR="${BUILD_DIR}/bin/${CONFIG}/validator.exe"
  if [ -x "${VALIDATOR}" ]; then
    echo "[StemDeck] validator 冒烟…"
    "${VALIDATOR}" "${BUNDLE}" | tail -n 4
  else
    echo "[StemDeck] 找不到 ${VALIDATOR}，跳过冒烟（post-build 那次仍已跑过）。"
  fi
fi

# ---- install：真实目录，不是链接 ----
mkdir -p "${INSTALL_PARENT}"

if [ -L "${DEST}" ]; then
  echo "[StemDeck] 移除旧的符号链接：${DEST}"
  rm -f "${DEST}" || true
  if [ -e "${DEST}" ] || [ -L "${DEST}" ]; then
    echo "[StemDeck] 旧链接移不掉，为避免误删构建产物，已中止。" >&2
    exit 1
  fi
elif [ -d "${DEST}" ]; then
  if [ ! -f "${DEST}/Contents/x86_64-win/StemDeck.vst3" ]; then
    echo "[StemDeck] ${DEST} 已存在但不是本插件的安装目录，为避免误删已中止。" >&2
    exit 1
  fi
  echo "[StemDeck] 移除上一次安装：${DEST}"
  rm -rf "${DEST}"
fi

cp -R "${BUNDLE}" "${DEST}"

INSTALLED_DLL="${DEST}/Contents/x86_64-win/StemDeck.vst3"
if [ -L "${DEST}" ] || [ ! -d "${DEST}" ] || [ ! -f "${INSTALLED_DLL}" ]; then
  echo "[StemDeck] 安装校验失败：${DEST}" >&2
  exit 1
fi

built_sum="$(sha256sum "${DLL}" | cut -d' ' -f1)"
installed_sum="$(sha256sum "${INSTALLED_DLL}" | cut -d' ' -f1)"
if [ "${built_sum}" != "${installed_sum}" ]; then
  echo "[StemDeck] 安装文件与构建产物不一致（${installed_sum} != ${built_sum}）" >&2
  exit 1
fi

echo "[StemDeck] 已安装（真实目录）：${DEST}"
echo "[StemDeck] sha256：${installed_sum}"
echo "[StemDeck] 提示：宿主需重新扫描 VST 路径才能看到新版本（REAPER：偏好设置 → 插件 → VST → 重新扫描）。"
