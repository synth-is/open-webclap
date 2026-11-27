# QDelay as a WebCLAP bundle: module.wasm (DSP, CLAP entry) and ui/ui.wasm (the editor). Configure with emcmake,
# see scripts/build-qdelay.sh. The bundle lands in web/qdelay.wclap, next to the test host page.

cmake_minimum_required(VERSION 3.20)
project(qdelay-webclap LANGUAGES C CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "Configure with emcmake (Emscripten toolchain)")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(KIT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(EXT "${KIT_ROOT}/external")
set(QDELAY "${EXT}/qdelay")
set(BUNDLE "${CMAKE_BINARY_DIR}/web/qdelay.wclap")
set(QDELAY_VERSION "1.2.3")

# ---------------------------------------------------------------------------------------------------------------
# JUCE with the wasm platform layer. Both modules use the GUI library: the processor needs juce_audio_processors
# (AudioProcessorValueTreeState) and non-template juce::dsp symbols, which live in juce_wasm's unity file.

set(JUCE_WEBCLAP_PLUGIN_DEFINITIONS
    JucePlugin_Name="QDelay"
    JucePlugin_Desc="QDelay"
    JucePlugin_Manufacturer="Tilr"
    JucePlugin_VersionString="${QDELAY_VERSION}"
    JucePlugin_IsSynth=0
    JucePlugin_WantsMidiInput=0
    JucePlugin_ProducesMidiOutput=0
    JucePlugin_IsMidiEffect=0
    JucePlugin_EditorRequiresKeyboardFocus=0)
include("${KIT_ROOT}/modules/juce_webclap/juce_webclap.cmake")

# ---------------------------------------------------------------------------------------------------------------
# Resources: the factory presets (XML) and the Ubuntu Medium font, embedded as BinaryData like upstream's
# juce_add_binary_data step. The editor uses BinaryData::UbuntuMedium_ttf; PresetMgr reads the presets from it.

file(GLOB_RECURSE QDELAY_RESOURCES "${QDELAY}/resources/*.*")
list(SORT QDELAY_RESOURCES)
set(GENERATED "${CMAKE_CURRENT_BINARY_DIR}/generated")

add_custom_command(
    OUTPUT "${GENERATED}/BinaryData.h" "${GENERATED}/BinaryData.cpp"
    COMMAND python3 "${KIT_ROOT}/scripts/binary_data.py" "${GENERATED}" BinaryData ${QDELAY_RESOURCES}
    DEPENDS ${QDELAY_RESOURCES} "${KIT_ROOT}/scripts/binary_data.py"
    VERBATIM)

# ---------------------------------------------------------------------------------------------------------------
# QDelay, unchanged sources (one patch, see below): the processor and its DSP in both modules (in ui.wasm as the
# editor's stand-in), the editor only in ui.wasm.

file(GLOB QDELAY_DSP_SOURCES "${QDELAY}/src/dsp/*.cpp")
file(GLOB QDELAY_UI_SOURCES "${QDELAY}/src/ui/*.cpp")

set(QDELAY_PROCESSOR_SOURCES
    "${QDELAY}/src/PluginProcessor.cpp"
    "${QDELAY}/src/PresetMgr.cpp"
    ${QDELAY_DSP_SOURCES}
    "${GENERATED}/BinaryData.cpp")

set(QDELAY_EDITOR_SOURCES
    "${QDELAY}/src/PluginEditor.cpp"
    ${QDELAY_UI_SOURCES})

set(QDELAY_INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_LIST_DIR}"
    "${CMAKE_CURRENT_LIST_DIR}/shim"
    "${GENERATED}"
    "${QDELAY}/src")

set(QDELAY_DEFINITIONS
    PROJECT_VERSION="${QDELAY_VERSION}" # as upstream's CMake defines it
    QDELAY_VERSION="${QDELAY_VERSION}")

# ---------------------------------------------------------------------------------------------------------------
# ui.wasm: editor + stand-in processor

add_executable(ui
    ui_main.cpp
    ${QDELAY_PROCESSOR_SOURCES}
    ${QDELAY_EDITOR_SOURCES})

target_include_directories(ui PRIVATE ${QDELAY_INCLUDE_DIRECTORIES})
target_compile_definitions(ui PRIVATE ${QDELAY_DEFINITIONS})
target_compile_options(ui PRIVATE -Wno-deprecated-declarations)
target_link_libraries(ui PRIVATE juce_wasm)
target_link_options(ui PRIVATE ${JUCE_WEBCLAP_UI_LINK_OPTIONS})
set_target_properties(ui PROPERTIES
    SUFFIX ".js"
    RUNTIME_OUTPUT_DIRECTORY "${BUNDLE}/ui")

# ---------------------------------------------------------------------------------------------------------------
# module.wasm: the processor as a CLAP plugin, without its editor (patches/qdelay-headless.patch)

add_executable(module
    dsp_main.cpp
    "${KIT_ROOT}/modules/juce_webclap/juce_webclap_clap.cpp"
    "${KIT_ROOT}/modules/juce_webclap/juce_webclap_standalone.cpp"
    ${QDELAY_PROCESSOR_SOURCES})

target_include_directories(module PRIVATE ${QDELAY_INCLUDE_DIRECTORIES} "${EXT}/clap/include")
target_compile_definitions(module PRIVATE ${QDELAY_DEFINITIONS} QDELAY_HEADLESS=1)
target_compile_options(module PRIVATE -Wno-deprecated-declarations)
target_link_libraries(module PRIVATE juce_wasm)
target_link_options(module PRIVATE ${JUCE_WEBCLAP_DSP_LINK_OPTIONS})
set_target_properties(module PROPERTIES
    SUFFIX ".wasm"
    RUNTIME_OUTPUT_DIRECTORY "${BUNDLE}")
