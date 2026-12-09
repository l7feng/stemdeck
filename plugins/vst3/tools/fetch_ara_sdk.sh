#!/usr/bin/env bash
# StemDeck S3 —— 拉取固定版本的 ARA SDK（Celemony）。
#
# SDK 本体不进 git（体积大、带子模块、许可以 Celemony 为准），
# 仓库里只保留这个固定版本拉取脚本 + plugins/vst3/THIRD_PARTY.md 的来源与许可记录。
#
# 用法：
#   bash plugins/vst3/tools/fetch_ara_sdk.sh [目标目录]
#
# 环境变量：
#   STEMDECK_ARA_SDK_DIR  目标目录（默认 D:/My-Software/ARA_SDK/2.3.0）
#   STEMDECK_PROXY        HTTPS 代理（默认 http://127.0.0.1:7897；设为 none 表示不走代理）
#
# 只取编译本插件需要的两个子模块：ARA_API / ARA_Library。
# ARA_Examples 不拉：示例只用于对照实现，不进构建。
set -euo pipefail

SDK_URL="https://github.com/Celemony/ARA_SDK.git"
SDK_TAG="releases/2.3.0"
SDK_COMMIT="0005c532bb03eb210e7bb490329fc6d7ba1792c7"

# releases/2.3.0 记录的子模块 commit（校验用，不一致就报错退出）
declare -A SUBMODULE_COMMIT=(
  [ARA_API]="65ec5c43b943a48cb5446f448a0492db6af8534b"
  [ARA_Library]="d18a6a5e489816316be84a9de0eaf7307bc1abe4"
)
SUBMODULES=(ARA_API ARA_Library)

TARGET="${1:-${STEMDECK_ARA_SDK_DIR:-D:/My-Software/ARA_SDK/2.3.0}}"
PROXY="${STEMDECK_PROXY-http://127.0.0.1:7897}"

# 代理只作用于本次 git 调用，不写进任何 git 配置。
git_() {
  if [ -z "$PROXY" ] || [ "$PROXY" = "none" ]; then
    git "$@"
  else
    git -c "http.proxy=${PROXY}" -c "https.proxy=${PROXY}" "$@"
  fi
}

echo "[StemDeck] 来源：${SDK_URL}"
echo "[StemDeck] 版本：${SDK_TAG} (${SDK_COMMIT})"
echo "[StemDeck] 目标：${TARGET}"
echo "[StemDeck] 代理：${PROXY:-（不使用）}"
echo "[StemDeck] 子模块：${SUBMODULES[*]}"

if [ -d "${TARGET}/.git" ]; then
  echo "[StemDeck] 目标目录已是 git 仓库，跳过 clone，直接校验。"
else
  mkdir -p "$(dirname "${TARGET}")"
  git_ clone --branch "${SDK_TAG}" --depth 1 "${SDK_URL}" "${TARGET}"
fi

git_ -C "${TARGET}" submodule update --init --recursive -- "${SUBMODULES[@]}"

fail=0

head_commit="$(git -C "${TARGET}" rev-parse HEAD)"
if [ "${head_commit}" != "${SDK_COMMIT}" ]; then
  echo "[StemDeck] 版本不符：HEAD=${head_commit} 期望=${SDK_COMMIT}"
  fail=1
else
  echo "[StemDeck] 主仓库 OK (${head_commit})"
fi

for sm in "${SUBMODULES[@]}"; do
  want="${SUBMODULE_COMMIT[$sm]}"
  got="$(git -C "${TARGET}/${sm}" rev-parse HEAD 2>/dev/null || echo MISSING)"
  if [ "${got}" != "${want}" ]; then
    echo "[StemDeck] 子模块 ${sm} 不符：${got} 期望=${want}"
    fail=1
  else
    echo "[StemDeck] 子模块 ${sm} OK (${got})"
  fi
done

for f in ARA_API/LICENSE.txt ARA_Library/LICENSE.txt ARA_Library/CMakeLists.txt; do
  if [ ! -f "${TARGET}/${f}" ]; then
    echo "[StemDeck] 缺少必要文件：${TARGET}/${f}"
    fail=1
  fi
done

if [ "${fail}" -ne 0 ]; then
  echo "[StemDeck] 校验失败，未写入来源记录。请检查上面的差异后重试。" >&2
  exit 1
fi

# 在 SDK 目录里留一份来源记录，方便日后核对本机这份 SDK 到底是哪个版本。
cat > "${TARGET}/STEMDECK_SOURCE.txt" <<EOF
source   : ${SDK_URL}
tag      : ${SDK_TAG}
commit   : ${SDK_COMMIT}
submodules:
$(for sm in "${SUBMODULES[@]}"; do printf '  %-16s %s\n' "${sm}" "${SUBMODULE_COMMIT[$sm]}"; done)
license  : Apache-2.0 (ARA_API/LICENSE.txt, ARA_Library/LICENSE.txt)
fetched  : $(date '+%Y-%m-%d %H:%M:%S %z') by plugins/vst3/tools/fetch_ara_sdk.sh
EOF

echo "[StemDeck] 完成。配置与编译："
echo "  cmake -S plugins/vst3 -B plugins/vst3/build -G \"Visual Studio 17 2022\" -A x64 -DVST3_SDK_ROOT=<vst3 sdk> -DARA_SDK_ROOT=${TARGET}"
echo "  cmake --build plugins/vst3/build --config Release --target StemDeck"
