# Wolf Shaper as a WebCLAP bundle: module.wasm only (the DPF CLAP plugin compiled to wasm, no editor — DPF's CLAP
# glue compiles the UI out when HAVE_DGL is undefined, distrho/src/DistrhoPluginCLAP.cpp:32). Configure with
# emcmake, see scripts/build-wolf-shaper.sh. The bundle lands in web/wolf-shaper.wclap, next to the test host page.

cmake_minimum_required(VERSION 3.20)
project(wolf-shaper-webclap LANGUAGES C CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "Configure with emcmake (Emscripten toolchain)")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(KIT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(EXT "${KIT_ROOT}/external")
set(WS "${EXT}/wolf-shaper")
set(DPF "${WS}/dpf")
set(BUNDLE "${CMAKE_BINARY_DIR}/web/wolf-shaper.wclap")

# Same flags as the kit's modules (modules/juce_webclap/juce_webclap.cmake): SIMD + wasm exceptions, exnref opt-in.
set(WEBCLAP_FLAGS -msimd128 -fwasm-exceptions)
if(WEBCLAP_EXNREF)
    list(APPEND WEBCLAP_FLAGS -sWASM_LEGACY_EXCEPTIONS=0)
endif()

# ---------------------------------------------------------------------------------------------------------------
# module.wasm: DPF's own CLAP entry (clap_entry) + the plugin's DSP, as a standalone wasm module importing only WASI

add_executable(module
    "${DPF}/distrho/src/DistrhoPluginCLAP.cpp"
    "${DPF}/distrho/src/DistrhoPlugin.cpp"
    "${WS}/src/WolfShaperPlugin.cpp"
    "${WS}/src/Structures/src/Graph.cpp"
    "${WS}/src/Structures/src/Oversampler.cpp"
    "${WS}/src/Structures/src/ParamSmooth.cpp"
    "${WS}/src/Utils/src/Mathf.cpp"
    "${WS}/libs/DSPFilters/source/Bessel.cpp"
    "${WS}/libs/DSPFilters/source/Biquad.cpp"
    "${WS}/libs/DSPFilters/source/Butterworth.cpp"
    "${WS}/libs/DSPFilters/source/Cascade.cpp"
    "${WS}/libs/DSPFilters/source/Filter.cpp"
    "${WS}/libs/DSPFilters/source/Param.cpp"
    "${WS}/libs/DSPFilters/source/PoleFilter.cpp"
    "${WS}/libs/DSPFilters/source/RBJ.cpp"
    "${WS}/libs/DSPFilters/source/RootFinder.cpp"
    "${KIT_ROOT}/modules/juce_webclap/juce_webclap_standalone.cpp")

target_include_directories(module PRIVATE
    "${WS}/src"
    "${WS}/src/Structures"
    "${WS}/src/Utils"
    "${WS}/libs/DSPFilters/include"
    "${DPF}/distrho"
    "${DPF}/distrho/src"
    "${DPF}/dgl")

target_compile_options(module PRIVATE ${WEBCLAP_FLAGS} -w)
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
