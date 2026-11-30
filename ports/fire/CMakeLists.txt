# Fire as a WebCLAP bundle: module.wasm (DSP, CLAP entry) and ui/ui.wasm (the editor). Configure with emcmake,
# see scripts/build-fire.sh. The bundle lands in web/fire.wclap, next to the test host page.

cmake_minimum_required(VERSION 3.20)
project(fire-webclap LANGUAGES C CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "Configure with emcmake (Emscripten toolchain)")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(KIT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(EXT "${KIT_ROOT}/external")
set(FIRE "${EXT}/fire")
set(BUNDLE "${CMAKE_BINARY_DIR}/web/fire.wclap")
set(FIRE_VERSION "2.1.0")

option(WEBCLAP_EXNREF "Build with exnref wasm exceptions (-sWASM_LEGACY_EXCEPTIONS=0, needs Emscripten >= 4.0.7)" OFF)
if(WEBCLAP_EXNREF)
    add_compile_options(-sWASM_LEGACY_EXCEPTIONS=0)
endif()
add_compile_options(-msimd128 -fwasm-exceptions -fno-math-errno -fno-trapping-math
    $<$<COMPILE_LANGUAGE:CXX>:-fno-char8_t>)

# ---------------------------------------------------------------------------------------------------------------
# JUCE with the wasm platform layer. Both modules use the GUI library (the processor's header chain pulls in
# Panels/TopPanel/Preset.h -> LookAndFeel etc.), so nothing reaches the windowing code and the linker drops it.

set(JUCE_WEBCLAP_PLUGIN_DEFINITIONS
    JucePlugin_Name="Fire"
    JucePlugin_Desc="Multiband distortion and modulation effect"
    JucePlugin_Manufacturer="Blue Wings Music"
    JucePlugin_VersionString="${FIRE_VERSION}"
    JucePlugin_IsSynth=0
    JucePlugin_WantsMidiInput=1
    JucePlugin_ProducesMidiOutput=0
    JucePlugin_IsMidiEffect=0
    JucePlugin_EditorRequiresKeyboardFocus=0)
include("${KIT_ROOT}/modules/juce_webclap/juce_webclap.cmake")

# ---------------------------------------------------------------------------------------------------------------
# Embedded resources: the four PNGs the editor draws (vintage_walnut, analog_tube_off/on, analog_tape_reel), as a
# JUCE-style BinaryData namespace. The images in assets/images are drawn as paths and are not embedded.

set(GENERATED "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(FIRE_PNGS "${FIRE}/assets/vintage_walnut.png" "${FIRE}/assets/analog_tube_off.png"
    "${FIRE}/assets/analog_tube_on.png" "${FIRE}/assets/analog_tape_reel.png")
add_custom_command(
    OUTPUT "${GENERATED}/BinaryData.h" "${GENERATED}/BinaryData.cpp"
    COMMAND python3 "${KIT_ROOT}/scripts/binary_data.py" "${GENERATED}" BinaryData ${FIRE_PNGS}
    DEPENDS ${FIRE_PNGS} "${KIT_ROOT}/scripts/binary_data.py"
    VERBATIM)

# Web fonts: the editor uses plain JUCE FontOptions (no custom family names beyond system ones, which fall back to
# the default sans-serif in the browser); DejaVu Sans is what every other port embeds.
set(WEB_FONT_FILES "${EXT}/fonts/DejaVuSans.ttf" "${EXT}/fonts/DejaVuSans-Bold.ttf")
add_custom_command(
    OUTPUT "${GENERATED}/WebFonts.h" "${GENERATED}/WebFonts.cpp"
    COMMAND python3 "${KIT_ROOT}/scripts/binary_data.py" "${GENERATED}" WebFonts ${WEB_FONT_FILES}
    DEPENDS ${WEB_FONT_FILES} "${KIT_ROOT}/scripts/binary_data.py"
    VERBATIM)

# ---------------------------------------------------------------------------------------------------------------
# Fire, unchanged sources (one patch, see below): the processor and its DSP in both modules (in ui.wasm as the
# editor's stand-in), the editor only in ui.wasm. The upstream build globs all of Source/; we do the same for the
# editor module and compile everything into the DSP module too — the processor header chain pulls in GUI headers
# regardless, so splitting would not shrink it much.

file(GLOB_RECURSE FIRE_SOURCES CONFIGURE_DEPENDS "${FIRE}/Source/*.cpp")

set(FIRE_INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_LIST_DIR}"
    "${GENERATED}"
    "${FIRE}/Source")

set(FIRE_DEFINITIONS FIRE_VERSION="${FIRE_VERSION}" VERSION="${FIRE_VERSION}")

# ---------------------------------------------------------------------------------------------------------------
# ui.wasm: editor + stand-in processor

add_executable(ui
    ui_main.cpp
    ${FIRE_SOURCES}
    "${GENERATED}/BinaryData.cpp"
    "${GENERATED}/WebFonts.cpp")

target_include_directories(ui PRIVATE ${FIRE_INCLUDE_DIRECTORIES})
target_compile_definitions(ui PRIVATE ${FIRE_DEFINITIONS})
target_compile_options(ui PRIVATE -Wno-deprecated-declarations)
target_link_libraries(ui PRIVATE juce_wasm_audio_formats)
target_link_options(ui PRIVATE ${JUCE_WEBCLAP_UI_LINK_OPTIONS})
set_target_properties(ui PROPERTIES
    SUFFIX ".js"
    RUNTIME_OUTPUT_DIRECTORY "${BUNDLE}/ui")

# ---------------------------------------------------------------------------------------------------------------
# module.wasm: the processor as a CLAP plugin, without its editor (patches/fire-headless.patch)

add_executable(module
    dsp_main.cpp
    "${KIT_ROOT}/modules/juce_webclap/juce_webclap_clap.cpp"
    "${KIT_ROOT}/modules/juce_webclap/juce_webclap_standalone.cpp"
    ${FIRE_SOURCES}
    "${GENERATED}/BinaryData.cpp")

target_include_directories(module PRIVATE ${FIRE_INCLUDE_DIRECTORIES} "${EXT}/clap/include")
target_compile_definitions(module PRIVATE ${FIRE_DEFINITIONS} FIRE_HEADLESS=1)
target_compile_options(module PRIVATE -Wno-deprecated-declarations)
target_link_libraries(module PRIVATE juce_wasm)
target_link_options(module PRIVATE ${JUCE_WEBCLAP_DSP_LINK_OPTIONS})
set_target_properties(module PROPERTIES
    SUFFIX ".wasm"
    RUNTIME_OUTPUT_DIRECTORY "${BUNDLE}")
