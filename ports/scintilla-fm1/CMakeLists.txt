# Scintilla FM-1 as a WebCLAP bundle: module.wasm only (a CLAP instrument with no editor of its own; the host
# serves the bundle). Configure with emcmake, see scripts/build-scintilla-fm1.sh. The bundle lands in
# web/scintilla-fm1.wclap, next to the test host.

cmake_minimum_required(VERSION 3.20)
project(scintilla-fm1-webclap LANGUAGES C CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "Configure with emcmake (Emscripten toolchain)")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(KIT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(ENGINE "${KIT_ROOT}/external/scintilla-fm1/engine")
set(CLAP_INCLUDE "${KIT_ROOT}/external/clap/include")
set(BUNDLE "${CMAKE_BINARY_DIR}/web/scintilla-fm1.wclap")

option(WEBCLAP_EXNREF "Build with exnref wasm exceptions (-sWASM_LEGACY_EXCEPTIONS=0, needs Emscripten >= 4.0.7)" OFF)

set(WEBCLAP_FLAGS -msimd128 -fwasm-exceptions)
if(WEBCLAP_EXNREF)
    list(APPEND WEBCLAP_FLAGS -sWASM_LEGACY_EXCEPTIONS=0)
endif()

# ---------------------------------------------------------------------------------------------------------------
# module.wasm: the hand-written CLAP wrapper (wrapper.c) around the engine's plain C (no JUCE), plus the kit's
# env shims so the module imports only WASI.

add_executable(module
    wrapper.c
    "${ENGINE}/sc_synth.c"
    "${ENGINE}/sc_voice.c"
    "${KIT_ROOT}/modules/juce_webclap/juce_webclap_standalone.cpp")

target_include_directories(module PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}"
    "${ENGINE}"
    "${CLAP_INCLUDE}")

target_compile_options(module PRIVATE ${WEBCLAP_FLAGS} -w)

# A standalone wasm module (no Emscripten JS), exporting clap_entry, malloc and the function table, importing only
# WASI: the same link options as the kit's DSP modules (modules/juce_webclap/juce_webclap.cmake).
target_link_options(module PRIVATE
    ${WEBCLAP_FLAGS}
    -sSTANDALONE_WASM=1
    --no-entry
    -sEXPORTED_FUNCTIONS=_malloc,_free
    -Wl,--export=clap_entry
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=32MB
    -sSTACK_SIZE=1MB
    -sALLOW_TABLE_GROWTH=1
    -sERROR_ON_UNDEFINED_SYMBOLS=1)

set_target_properties(module PROPERTIES
    SUFFIX ".wasm"
    RUNTIME_OUTPUT_DIRECTORY "${BUNDLE}")
