#!/usr/bin/env bash
# StemDeck S2 —— 拉取固定版本的 VST3 SDK。
#
# SDK 本体不进 git（体积大、自带子模块、许可以 Steinberg 为准），
# 仓库里只保留这个固定版本拉取脚本 + plugins/vst3/THIRD_PARTY.md 的来源与许可记录。
#
# 用法：
#   bash plugins/vst3/tools/fetch_vst3sdk.sh [目标目录]
#
# 环境变量：
#   STEMDECK_VST3_SDK_DIR  目标目录（默认 D:/My-Software/VST3-SDK/v3.8.1_build_84）
#   STEMDECK_PROXY         HTTPS 代理（默认 http://127.0.0.1:7897；设为 none 表示不走代理）
#
# 只取编译本插件需要的四个子模块：base / cmake / pluginterfaces / public.sdk。
# doc / tutorials / vstgui4 不拉：本插件是 VST3 SDK 直写，不启用 VSTGUI，也不需要示例与文档。
set -euo pipefail

SDK_URL="https://github.com/steinbergmedia/vst3sdk.git"
SDK_TAG="v3.8.1_build_84"
SDK_COMMIT="3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96"

# v3.8.1_build_84 记录的子模块 commit（校验用，不一致就报错退出）
declare -A SUBMODULE_COMMIT=(
  [base]="fcf9da0bd27a16f7f03773a3a39822f28f5c8477"
  [cmake]="054c9143cbb8d47fc4694e473f2ee3b4d951a8f5"
  [pluginterfaces]="4f547e8e102b47de4a8b8aaf343c73b700786372"
  [public.sdk]="586dc5e6c8012c3e4b01c79389375cbe96bdb1da"
)
SUBMODULES=(base cmake pluginterfaces public.sdk)

TARGET="${1:-${STEMDECK_VST3_SDK_DIR:-D:/My-Software/VST3-SDK/${SDK_TAG}}}"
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

for f in LICENSE.txt VST3_Usage_Guidelines.pdf; do
  if [ ! -f "${TARGET}/${f}" ]; then
    echo "[StemDeck] 缺少许可文件：${TARGET}/${f}"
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
license  : MIT (LICENSE.txt) + VST3_Usage_Guidelines.pdf
fetched  : $(date '+%Y-%m-%d %H:%M:%S %z') by plugins/vst3/tools/fetch_vst3sdk.sh
EOF

echo "[StemDeck] 完成。配置与编译："
echo "  cmake -S plugins/vst3 -B plugins/vst3/build -G \"Visual Studio 17 2022\" -A x64 -DVST3_SDK_ROOT=${TARGET}"
echo "  cmake --build plugins/vst3/build --config Release --target StemDeck"
