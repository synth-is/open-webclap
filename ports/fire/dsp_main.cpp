/*
    Fire as module.wasm: the processor, unchanged, wrapped by juce_webclap_clap.cpp. No editor code.

    PluginProcessor.cpp is compiled with FIRE_HEADLESS (patches/fire-headless.patch), which leaves out hasEditor()
    and createEditor(); they are defined here: the editor runs in the page (ui.wasm), not in this module. The
    processor needs JUCE's GUI modules all the same (AudioProcessorValueTreeState lives in juce_audio_processors,
    and its header chain pulls in Panels/TopPanel/Preset.h -> LookAndFeel etc.), so this module links them;
    nothing reaches the windowing code, so the linker drops it and the module still imports only WASI.
*/

#include <juce_webclap/juce_webclap_clap.h>

#include <clap/plugin-features.h>

#include "PluginProcessor.h"

bool FireAudioProcessor::hasEditor() const { return false; }
juce::AudioProcessorEditor* FireAudioProcessor::createEditor() { return nullptr; }

const juce::webclap::ClapPluginInfo& juce::webclap::getClapPluginInfo()
{
    static const char* const features[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr };

    static const ClapPluginInfo info {
        "com.bluewingsmusic.Fire",
        "Fire",
        "Blue Wings Music",
        "https://github.com/jerryuhoo/fire",
        FIRE_VERSION,
        "Multiband distortion and modulation effect",
        features,
        "/ui/index.html",
        900, // the editor at 100 % scale
        700
    };

    return info;
}
