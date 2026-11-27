/*
    QDelay as module.wasm: the processor, unchanged, wrapped by juce_webclap_clap.cpp. No editor code.

    PluginProcessor.cpp is compiled with QDELAY_HEADLESS (patches/qdelay-headless.patch), which leaves out
    hasEditor() and createEditor(); they are defined here: the editor runs in the page (ui.wasm), not in this module.
    The processor needs JUCE's GUI modules all the same (AudioProcessorValueTreeState lives in juce_audio_processors,
    and it uses non-template juce::dsp symbols from juce_dsp), so this module links them; nothing reaches the
    windowing code, so the linker drops it and the module still imports only WASI.

    No PageExtension: the editor is fully parameter-driven (APVTS attachments) and exchanges nothing besides
    parameters and state. The EQ FFT / rms meters read getters that stay at their defaults in ui.wasm — harmless
    for a stand-in processor.
*/

#include <juce_webclap/juce_webclap_clap.h>

#include <clap/plugin-features.h>

#include "PluginProcessor.h"

bool QDelayAudioProcessor::hasEditor() const { return false; }
juce::AudioProcessorEditor* QDelayAudioProcessor::createEditor() { return nullptr; }

const juce::webclap::ClapPluginInfo& juce::webclap::getClapPluginInfo()
{
    static const char* const features[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr };

    static const ClapPluginInfo info {
        "com.tilr.qdelay",
        "QDelay",
        "Tilr",
        "https://github.com/tiagolr/qdelay",
        QDELAY_VERSION,
        "Multi-zone delay with diffusion, EQ and saturation, the editor runs in the page",
        features,
        "/ui/index.html",
        640, // the editor at 100 % scale
        650
    };

    return info;
}
