# Cutefish AI Studio (`cutefish-aistudio`)

Local AI inference provider daemon and CLI for Cutefish OS, built in C++20 on `Cutefish::ToolkitBase` (`EventLoop`, `sd_bus` D-Bus, `Json`).

## Features (Phase 1 MVP)
- **`cutefish-aistudiod`:** Background daemon exposing:
  - OpenAI-compatible HTTP/1.1 + SSE API on `127.0.0.1:11434` (`/health`, `/v1/models`, `/v1/chat/completions`).
  - Session D-Bus service `org.cutefish.AIStudio` (`ListModels`, `LoadModel`, `UnloadModel`, `Status`).
  - Pluggable inference engine: `llama.cpp` GGUF backend (`-DENABLE_LLAMA_CPP=ON`) or built-in mock backend for offline testing.
- **`cutefish-aistudio-cli`:** CLI client for D-Bus control (`status`, `list`, `load`, `unload`) and streaming `chat`.

## Build

```bash
mkdir build && cd build
cmake -G Ninja ..
ninja
ctest --output-on-failure
```

To enable real local GGUF inference with `llama.cpp`:

```bash
git clone https://github.com/ggml-org/llama.cpp third_party/llama.cpp
cmake -G Ninja -B build -DENABLE_LLAMA_CPP=ON
cmake --build build
```
# cutefish-aistudio
