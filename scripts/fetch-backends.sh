#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
mkdir -p "${ROOT_DIR}/third_party"

if [ ! -d "${ROOT_DIR}/third_party/llama.cpp/.git" ]; then
    git clone --depth 1 https://github.com/ggml-org/llama.cpp "${ROOT_DIR}/third_party/llama.cpp"
fi

if [ ! -d "${ROOT_DIR}/third_party/whisper.cpp/.git" ]; then
    git clone --depth 1 https://github.com/ggml-org/whisper.cpp "${ROOT_DIR}/third_party/whisper.cpp"
fi

echo "Backends ready in ${ROOT_DIR}/third_party"
