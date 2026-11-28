cmake_minimum_required(VERSION 3.22)

project(cutefish-aistudio
    VERSION 0.1.0
    DESCRIPTION "Cutefish OS Local AI Provider Daemon and CLI"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(GNUInstallDirs)
option(ENABLE_LLAMA_CPP "Build with llama.cpp local GGUF inference backend" OFF)
option(ENABLE_WHISPER_CPP "Build with whisper.cpp local speech-to-text backend" OFF)
option(BUILD_GUI "Build Cutefish AI Studio GUI (requires Cutefish::Toolkit)" OFF)
option(BUILD_TESTING "Build unit tests" ON)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)

# Locate Cutefish::ToolkitBase either from an installed CutefishToolkit or
# directly from the sibling ../cutefish-toolkit checkout.
find_package(CutefishToolkit QUIET)
if(NOT TARGET Cutefish::ToolkitBase)
    set(CUTEFISH_TOOLKIT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../cutefish-toolkit"
        CACHE PATH "Path to cutefish-toolkit source tree")
    if(NOT EXISTS "${CUTEFISH_TOOLKIT_DIR}/src/base/CMakeLists.txt")
        message(FATAL_ERROR
            "Cutefish::ToolkitBase not found. Install CutefishToolkit or set CUTEFISH_TOOLKIT_DIR.")
    endif()
    pkg_check_modules(Systemd REQUIRED IMPORTED_TARGET libsystemd)
    pkg_check_modules(Icu REQUIRED IMPORTED_TARGET icu-uc icu-i18n)
    add_subdirectory("${CUTEFISH_TOOLKIT_DIR}/src/base" "${CMAKE_CURRENT_BINARY_DIR}/toolkit-base")
    # cutefish-toolkit/src/base/CMakeLists.txt uses ${PROJECT_SOURCE_DIR}/src, so
    # point it to cutefish-toolkit's src/ when built as a subproject.
    target_include_directories(cutefish-toolkit-base PUBLIC "${CUTEFISH_TOOLKIT_DIR}/src")
    target_link_libraries(cutefish-toolkit-base PUBLIC PkgConfig::Systemd PkgConfig::Icu Threads::Threads)
endif()

if(ENABLE_LLAMA_CPP)
    find_package(llama QUIET)
    if(NOT TARGET llama)
        set(LLAMA_CPP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llama.cpp"
            CACHE PATH "Path to llama.cpp source tree")
        if(NOT EXISTS "${LLAMA_CPP_DIR}/CMakeLists.txt")
            message(FATAL_ERROR
                "ENABLE_LLAMA_CPP=ON but llama.cpp not found at ${LLAMA_CPP_DIR}. "
                "Clone llama.cpp there or set LLAMA_CPP_DIR.")
        endif()
        set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
        add_subdirectory("${LLAMA_CPP_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/llama.cpp")
    endif()
endif()

if(ENABLE_WHISPER_CPP)
    find_package(whisper QUIET)
    if(NOT TARGET whisper)
        set(WHISPER_CPP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/whisper.cpp"
            CACHE PATH "Path to whisper.cpp source tree")
        if(NOT EXISTS "${WHISPER_CPP_DIR}/CMakeLists.txt")
            message(FATAL_ERROR
                "ENABLE_WHISPER_CPP=ON but whisper.cpp not found at ${WHISPER_CPP_DIR}. "
                "Clone whisper.cpp there or set WHISPER_CPP_DIR.")
        endif()
        set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
        add_subdirectory("${WHISPER_CPP_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/whisper.cpp")
    endif()
endif()

add_library(cutefish-aistudio-core STATIC
    src/core/model_registry.cpp
    src/core/model_manager.cpp
    src/core/huggingface_client.cpp
    src/core/download_manager.cpp
    src/core/inference_engine.cpp
    src/core/speech_engine.cpp
    src/core/http_server.cpp
    src/core/dbus_service.cpp
)

target_include_directories(cutefish-aistudio-core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(cutefish-aistudio-core
    PUBLIC
        Cutefish::ToolkitBase
        Threads::Threads
)

if(ENABLE_LLAMA_CPP)
    target_compile_definitions(cutefish-aistudio-core PUBLIC CUTEFISH_AI_WITH_LLAMA=1)
    target_link_libraries(cutefish-aistudio-core PUBLIC llama)
endif()

if(ENABLE_WHISPER_CPP)
    target_compile_definitions(cutefish-aistudio-core PUBLIC CUTEFISH_AI_WITH_WHISPER=1)
    target_link_libraries(cutefish-aistudio-core PUBLIC whisper)
endif()

add_executable(cutefish-aistudiod
    src/daemon/main.cpp
)
target_link_libraries(cutefish-aistudiod PRIVATE cutefish-aistudio-core)

add_executable(cutefish-aistudio-cli
    src/cli/main.cpp
)
target_link_libraries(cutefish-aistudio-cli PRIVATE cutefish-aistudio-core)

install(TARGETS cutefish-aistudiod cutefish-aistudio-cli
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

set(FRAMEWORK_CLIENT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../cutefish-framework/clients/aistudio")
if(EXISTS "${FRAMEWORK_CLIENT_DIR}/aistudio.cpp")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/framework-include/cutefish")
    file(CREATE_LINK "${FRAMEWORK_CLIENT_DIR}"
        "${CMAKE_CURRENT_BINARY_DIR}/framework-include/cutefish/aistudio" SYMBOLIC)
endif()

if(BUILD_GUI OR TARGET Cutefish::Toolkit)
    if(NOT TARGET Cutefish::Toolkit)
        message(FATAL_ERROR "BUILD_GUI=ON requires Cutefish::Toolkit (build/install cutefish-toolkit first)")
    endif()
    add_executable(cutefish-aistudio-gui
        src/gui/main.cpp
        "${FRAMEWORK_CLIENT_DIR}/aistudio.cpp"
    )
    target_include_directories(cutefish-aistudio-gui PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/framework-include"
    )
    target_link_libraries(cutefish-aistudio-gui PRIVATE Cutefish::Toolkit)
    install(TARGETS cutefish-aistudio-gui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(BUILD_TESTING)
    enable_testing()
    add_executable(cutefish-aistudio-tests
        tests/test_core.cpp
    )
    target_link_libraries(cutefish-aistudio-tests PRIVATE cutefish-aistudio-core)
    add_test(NAME core_tests COMMAND cutefish-aistudio-tests)

    # Also compile and verify the cutefish-framework AIStudioClient library source.
    if(EXISTS "${FRAMEWORK_CLIENT_DIR}/aistudio.cpp")
        add_library(cutefish-aistudio-client-check STATIC
            "${FRAMEWORK_CLIENT_DIR}/aistudio.cpp"
        )
        target_include_directories(cutefish-aistudio-client-check PUBLIC
            "${CMAKE_CURRENT_BINARY_DIR}/framework-include"
        )
        target_link_libraries(cutefish-aistudio-client-check PUBLIC Cutefish::ToolkitBase)
    endif()
endif()
