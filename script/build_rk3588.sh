#!/usr/bin/env bash
set -euo pipefail

# RK3588 aarch64 cross build script.
# For another machine/SDK, normally only change TOOLCHAIN_DIR below,
# or override it when running:
#   TOOLCHAIN_DIR=/path/to/toolchain/bin ./build_rk3588.sh
#
# Usage:
#   ./build_rk3588.sh             # build main app only
#   ./build_rk3588.sh --tests     # build main app + test tools
#   ./build_rk3588.sh --clean     # remove build dir before building
#   ./build_rk3588.sh --tests --clean

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "${SCRIPT_DIR}")"

#改一下交叉编译工具路径
TOOLCHAIN_DIR="${TOOLCHAIN_DIR:-/home/xjs/study_project/RK3588_SDK/linux_r8_sdk/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin}"
CC="${CC:-${TOOLCHAIN_DIR}/aarch64-none-linux-gnu-gcc}"
CXX="${CXX:-${TOOLCHAIN_DIR}/aarch64-none-linux-gnu-g++}"

# Optional: if your SDK has a target sysroot, set SYSROOT=/path/to/sysroot.
# The copied headers/libs under thirdparty are still used for project dependencies.
SYSROOT="${SYSROOT:-}"
BUILD_DIR="${BUILD_DIR:-${PROJECT_DIR}/build-rk3588}"
THIRDPARTY_DIR="${THIRDPARTY_DIR:-${PROJECT_DIR}/thirdparty}"
BUILD_TYPE="${BUILD_TYPE:-Release}"

BUILD_TESTS="${BUILD_TESTS:-OFF}"
CLEAN=0

usage() {
    cat <<EOF
Usage:
  $0 [--tests] [--clean]
  $0 --help

Options:
  --tests    Build test executables, including test_param_sweep.
  --clean    Remove build directory before configuring.
  -h,--help  Show this help.

Environment:
  TOOLCHAIN_DIR=/path/to/toolchain/bin
  BUILD_DIR=/path/to/build-dir
  THIRDPARTY_DIR=/path/to/thirdparty
  BUILD_TYPE=Release|Debug
  BUILD_TESTS=ON|OFF
  JOBS=<parallel jobs>
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --tests)
            BUILD_TESTS=ON
            shift
            ;;
        --clean)
            CLEAN=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown argument: $1" >&2
            usage
            exit 1
            ;;
    esac
done

if [[ "${CLEAN}" == "1" ]]; then
    rm -rf "${BUILD_DIR}"
fi

if [[ ! -x "${CC}" ]]; then
    echo "C compiler not found or not executable: ${CC}" >&2
    echo "Please edit TOOLCHAIN_DIR in this script, or run with TOOLCHAIN_DIR=/path/to/bin" >&2
    exit 1
fi

if [[ ! -x "${CXX}" ]]; then
    echo "C++ compiler not found or not executable: ${CXX}" >&2
    echo "Please edit TOOLCHAIN_DIR in this script, or run with TOOLCHAIN_DIR=/path/to/bin" >&2
    exit 1
fi

if [[ ! -d "${THIRDPARTY_DIR}" ]]; then
    echo "thirdparty directory not found: ${THIRDPARTY_DIR}" >&2
    exit 1
fi

cmake_args=(
    -S "${PROJECT_DIR}"
    -B "${BUILD_DIR}"
    -DCMAKE_SYSTEM_NAME=Linux
    -DCMAKE_SYSTEM_PROCESSOR=aarch64
    -DCMAKE_C_COMPILER="${CC}"
    -DCMAKE_CXX_COMPILER="${CXX}"
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}"
    -DTHIRD_PARTY_ROOT="${THIRDPARTY_DIR}"
    -DRKNN_PATH="${THIRDPARTY_DIR}/rknn"
    -DMPP_PATH="${THIRDPARTY_DIR}/mpp"
    -DRGA_PATH="${THIRDPARTY_DIR}/rga"
    -DFFMPEG_PATH="${THIRDPARTY_DIR}/ffmpeg-lite"
    -DOPENCV_PATH="${THIRDPARTY_DIR}/opencv4-1"
    -DBUILD_TESTS="${BUILD_TESTS}"
)

if [[ -n "${SYSROOT}" ]]; then
    cmake_args+=(
        -DCMAKE_SYSROOT="${SYSROOT}"
        -DCMAKE_FIND_ROOT_PATH="${SYSROOT};${THIRDPARTY_DIR}"
    )
fi

cmake "${cmake_args[@]}"
cmake --build "${BUILD_DIR}" --parallel "${JOBS:-$(nproc)}"

echo
if [[ "${BUILD_TESTS}" == "ON" ]]; then
    echo "Build finished: ${BUILD_DIR}/low_power_detection"
    echo "Test tools:     ${BUILD_DIR}/test/"
    echo "Sweep test:     ${BUILD_DIR}/test/test_param_sweep"
else
    echo "Build finished: ${BUILD_DIR}/low_power_detection"
    echo "Tests disabled. Build with: $0 --tests"
fi
