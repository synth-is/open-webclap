# Spectral Shift as a WebCLAP bundle: module.wasm (DSP, CLAP entry) and ui/ui.wasm (the editor). Configure with emcmake,
# see scripts/build-spectral-shift.sh. The bundle lands in web/spectral-shift.wclap, next to the test host page.

cmake_minimum_required(VERSION 3.20)
project(spectral-shift-webclap LANGUAGES C CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "Configure with emcmake (Emscripten toolchain)")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(KIT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(EXT "${KIT_ROOT}/external")
set(SPECTRALSHIFT "${EXT}/spectralshift")
set(BUNDLE "${CMAKE_BINARY_DIR}/web/spectral-shift.wclap")
set(SPECTRALSHIFT_VERSION "0.1.1")

# ---------------------------------------------------------------------------------------------------------------
# JUCE with the wasm platform layer. Both modules use the GUI library: the processor needs juce_audio_processors
# (AudioProcessorValueTreeState) and non-template juce::dsp symbols (FFT, WindowingFunction, IIR::Filter), which
# live in juce_wasm's unity file. Nothing reaches the windowing code, so the linker drops it from module.wasm.

set(JUCE_WEBCLAP_PLUGIN_DEFINITIONS
    JucePlugin_Name="Spectral Shift"
    JucePlugin_Desc="Spectral Shift"
    JucePlugin_Manufacturer="trencrumb"
    JucePlugin_VersionString="${SPECTRALSHIFT_VERSION}"
    JucePlugin_IsSynth=0
    JucePlugin_WantsMidiInput=0
    JucePlugin_ProducesMidiOutput=0
    JucePlugin_IsMidiEffect=0
    JucePlugin_EditorRequiresKeyboardFocus=0)
include("${KIT_ROOT}/modules/juce_webclap/juce_webclap.cmake")

# ---------------------------------------------------------------------------------------------------------------
# Web fonts: the editor uses plain JUCE FontOptions (no custom family names), so it needs a default sans-serif
# registered in ui_main.cpp. The kit has no built-in one; DejaVu Sans is what every other port embeds.

set(WEB_FONT_FILES "${EXT}/fonts/DejaVuSans.ttf" "${EXT}/fonts/DejaVuSans-Bold.ttf")
set(GENERATED "${CMAKE_CURRENT_BINARY_DIR}/generated")

add_custom_command(
    OUTPUT "${GENERATED}/WebFonts.h" "${GENERATED}/WebFonts.cpp"
    COMMAND python3 "${KIT_ROOT}/scripts/binary_data.py" "${GENERATED}" WebFonts ${WEB_FONT_FILES}
    DEPENDS ${WEB_FONT_FILES} "${KIT_ROOT}/scripts/binary_data.py"
    VERBATIM)

# ---------------------------------------------------------------------------------------------------------------
# Spectral Shift, unchanged sources (one patch, see below): the processor and its DSP in both modules (in ui.wasm as
# the editor's stand-in), the editor only in ui.wasm. The editor loads no resources (no images, presets or samples),
# so there is no BinaryData step.

set(SPECTRALSHIFT_PROCESSOR_SOURCES
    "${SPECTRALSHIFT}/Source/PluginProcessor.cpp"
    "${SPECTRALSHIFT}/Source/PresetManager.cpp")

set(SPECTRALSHIFT_EDITOR_SOURCES
    "${SPECTRALSHIFT}/Source/PluginEditor.cpp"
    "${SPECTRALSHIFT}/Source/Component/XYPad.cpp")

set(SPECTRALSHIFT_INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_LIST_DIR}"
    "${GENERATED}"
    "${SPECTRALSHIFT}/Source"
    "${EXT}/signalsmith-stretch/include"
    "${EXT}/linear/include")

set(SPECTRALSHIFT_DEFINITIONS
    SPECTRALSHIFT_VERSION="${SPECTRALSHIFT_VERSION}")

# ---------------------------------------------------------------------------------------------------------------
# ui.wasm: editor + stand-in processor

add_executable(ui
    ui_main.cpp
    ${SPECTRALSHIFT_PROCESSOR_SOURCES}
    ${SPECTRALSHIFT_EDITOR_SOURCES}
    "${GENERATED}/WebFonts.cpp")

target_include_directories(ui PRIVATE ${SPECTRALSHIFT_INCLUDE_DIRECTORIES})
target_compile_definitions(ui PRIVATE ${SPECTRALSHIFT_DEFINITIONS})
target_compile_options(ui PRIVATE -Wno-deprecated-declarations)
target_link_libraries(ui PRIVATE juce_wasm)
target_link_options(ui PRIVATE ${JUCE_WEBCLAP_UI_LINK_OPTIONS})
set_target_properties(ui PROPERTIES
    SUFFIX ".js"
    RUNTIME_OUTPUT_DIRECTORY "${BUNDLE}/ui")

# ---------------------------------------------------------------------------------------------------------------
# module.wasm: the processor as a CLAP plugin, without its editor (patches/spectral-shift-headless.patch)

add_executable(module
    dsp_main.cpp
    "${KIT_ROOT}/modules/juce_webclap/juce_webclap_clap.cpp"
    "${KIT_ROOT}/modules/juce_webclap/juce_webclap_standalone.cpp"
    ${SPECTRALSHIFT_PROCESSOR_SOURCES})

target_include_directories(module PRIVATE ${SPECTRALSHIFT_INCLUDE_DIRECTORIES} "${EXT}/clap/include")
target_compile_definitions(module PRIVATE ${SPECTRALSHIFT_DEFINITIONS} SPECTRAL_SHIFT_HEADLESS=1)
target_compile_options(module PRIVATE -Wno-deprecated-declarations)
target_link_libraries(module PRIVATE juce_wasm)
target_link_options(module PRIVATE ${JUCE_WEBCLAP_DSP_LINK_OPTIONS})
set_target_properties(module PROPERTIES
    SUFFIX ".wasm"
    RUNTIME_OUTPUT_DIRECTORY "${BUNDLE}")
