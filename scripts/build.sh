#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"

LLAMA_FLAG="-DENABLE_LLAMA_CPP=OFF"
WHISPER_FLAG="-DENABLE_WHISPER_CPP=OFF"

if [ -f "${ROOT_DIR}/third_party/llama.cpp/CMakeLists.txt" ]; then
    LLAMA_FLAG="-DENABLE_LLAMA_CPP=ON"
fi
if [ -f "${ROOT_DIR}/third_party/whisper.cpp/CMakeLists.txt" ]; then
    WHISPER_FLAG="-DENABLE_WHISPER_CPP=ON"
fi

cmake -G Ninja -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
    "${LLAMA_FLAG}" "${WHISPER_FLAG}" "$@"
cmake --build "${BUILD_DIR}"
ctest --test-dir "${BUILD_DIR}" --output-on-failure
