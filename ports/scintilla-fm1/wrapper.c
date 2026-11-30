/* SPDX-License-Identifier: GPL-3.0-only */
/*
    Scintilla FM-1 as a WebCLAP instrument: a hand-written CLAP wrapper around the engine/ of
    joakimeriksson/scintilla-fm1 v0.3.2 (c9465b4), plain C, no JUCE.

    The engine is integer fixed-point firmware for the M-VAVE FM-1 and runs at a fixed SC_FS = 44100 Hz
    (engine/sc_fixed.h): sc_render() adds up to 256 interleaved stereo Q15 frames per call. This wrapper
    resamples the engine's output to the host rate with linear interpolation (the instrument has no audio
    input, so only the output path needs it), so the gate can run at 48 kHz.

    Notes arrive as CLAP note events (and raw MIDI note on/off + pitch bend); they go straight to
    sc_note_on / sc_note_off / sc_pitch_bend, which are render-context calls. Parameters map onto the
    sc_patch_t fields (Q16 plain values); a change posts SC_EV_PATCH, which sc_render()'s drain applies.
    clap.state saves/loads the whole patch + perf section.

    The module is a standalone wasm (imports only WASI, exports clap_entry/malloc/memory/the function
    table), linked with the same options as the kit's DSP modules (modules/juce_webclap/juce_webclap.cmake);
    modules/webclap/wasi_shim.cpp supplies the env shims (getentropy via WASI random_get, the read-only
    filesystem stubs, emscripten_notify_memory_growth).

    One audio input port is exposed even though the instrument ignores it: the rack's wclap processor
    (burst src/rack/wclap-unit.mjs) always feeds input port 0 and wclap-rack's render() refuses to run
    with an input when the plugin has no input port.

    The plugin also has a webview UI (clap.gui with the "webview" API + clap.webview/3): the bundle
    ships a pure-JS editor at ui/index.html, which the host loads in an iframe and talks to with the
    juce_webclap frame protocol (modules/juce_webclap/juce_webclap_protocol.h). On hello the wrapper
    sends a paramInfo frame (type 64, port-own: id/flags/min/max/def/name/module/unit/labels per param),
    a presets frame (type 65, port-own: the engine's 80 factory patch names) and a snapshot (type 2,
    normalised values); the page sends param (3, normalised), gesture (4), midi (8) and preset-load
    (65, u32 index) frames back — a preset load is answered with a fresh snapshot.
*/

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clap/clap.h"
#include "clap/entry.h"
#include "clap/events.h"
#include "clap/plugin.h"
#include "clap/process.h"
#include "clap/audio-buffer.h"
#include "clap/stream.h"
#include "clap/factory/plugin-factory.h"
#include "clap/ext/params.h"
#include "clap/ext/state.h"
#include "clap/ext/audio-ports.h"
#include "clap/ext/note-ports.h"
#include "clap/ext/latency.h"
#include "clap/ext/tail.h"
#include "clap/ext/gui.h"
#include "clap/ext/draft/webview.h"
#include "clap/plugin-features.h"
#include "clap/id.h"

#include "sc_fixed.h"
#include "sc_synth.h"
#include "sc_presets.h"

#define CLAP_ID "com.joakimeriksson.scintilla-fm1"
#define PLUGIN_NAME "Scintilla FM-1"
#define PLUGIN_VERSION "0.3.2"

/* The engine's output buffer: sc_render() renders at most 256 frames per call into it; render_chunk()
 * keeps enough engine frames for one host chunk (see there). */
#define ENG_CAP 4096

typedef struct
{
    clap_plugin_t plugin; /* must be first: plugin_data points back to this struct */
    const clap_host_t *host;
    sc_synth_t synth;
    bool active;
    uint32_t rate;        /* host sample rate, rounded to an integer */
    int32_t tune_st;      /* the Tune parameter (the engine's patch.tune is unused by the engine) */
    /* output resampler 44100 -> host rate, linear interpolation */
    int32_t eng[2 * ENG_CAP]; /* interleaved stereo Q15 engine frames */
    uint32_t eng_len;         /* valid frames in eng[] */
    uint64_t eng_base;        /* engine frame index of eng[0] */
    uint64_t host_frames;     /* host frames rendered so far */
    /* webview UI (clap.gui + clap.webview/3) */
    const clap_host_webview_t *host_webview; /* cached at init, NULL if the host has no webview ext */
    bool gui_created, gui_open;
    uint8_t frame[32768];     /* scratch for one outbound protocol frame */
} sc_plugin_t;

/* ------------------------------------------------------------------ parameters */

enum { K_Q16 = 0, K_SEMI, K_CUT96, K_ENVST, K_MS, K_HZ, K_I8, K_PAN, K_TUNE };

typedef struct
{
    clap_id id;
    const char *name;
    const char *module;
    double min, max, def;
    uint32_t flags;
    int kind;
    size_t off;                /* offset into sc_patch_t (K_TUNE: unused) */
    const char *const *labels; /* enum labels, or NULL */
    const char *unit;
} pdef_t;

static const char *const WAVE_LABELS[] = { "Triangle", "Saw", "Square", "Sine", "Noise", NULL };
static const char *const VM_LABELS[] = { "Single", "Split", "Double", NULL };
static const char *const ONOFF_LABELS[] = { "Off", "On", NULL };

#define LAYER_MOD(L) ((L) == 0 ? "Layer 1 (Upper)" : "Layer 2 (Lower)")
#define AUTOMATABLE CLAP_PARAM_IS_AUTOMATABLE

/* One entry per layer control, for layer L (0 = upper, 1 = lower). */
#define LAYER(ID, L)                                                                                                                                 \
    { ID + 0, "Osc 1 Wave", LAYER_MOD(L), 0, 4, 1, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, layer[L].o1_wave), WAVE_LABELS, "" }, \
    { ID + 1, "Osc 1 Octave", LAYER_MOD(L), -2, 2, 0, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, layer[L].o1_oct), NULL, "oct" }, \
    { ID + 2, "Osc 1 PWM", LAYER_MOD(L), 0, 1, 0.5, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, layer[L].o1_pwm), NULL, "" },                 \
    { ID + 3, "Osc 2 Wave", LAYER_MOD(L), 0, 4, 1, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, layer[L].o2_wave), WAVE_LABELS, "" }, \
    { ID + 4, "Osc 2 Octave", LAYER_MOD(L), -2, 2, 0, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, layer[L].o2_oct), NULL, "oct" }, \
    { ID + 5, "Osc 2 Detune", LAYER_MOD(L), -1200, 1200, 0, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, layer[L].o2_detune), NULL, "cents" },        \
    { ID + 6, "Mix Osc 1", LAYER_MOD(L), 0, 1, 0.7, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, layer[L].mix_o1), NULL, "" },                          \
    { ID + 7, "Mix Osc 2", LAYER_MOD(L), 0, 1, 0.3, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, layer[L].mix_o2), NULL, "" },                          \
    { ID + 8, "Mix Noise", LAYER_MOD(L), 0, 1, 0, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, layer[L].mix_noise), NULL, "" },                        \
    { ID + 9, "Cutoff", LAYER_MOD(L), 0, 127, 72, AUTOMATABLE, K_CUT96, offsetof(sc_patch_t, layer[L].cutoff), NULL, "st" },                       \
    { ID + 10, "Resonance", LAYER_MOD(L), 0, 1, 0.2, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, layer[L].reso), NULL, "" },                          \
    { ID + 11, "Filter Env Amt", LAYER_MOD(L), -60, 60, 10, AUTOMATABLE, K_ENVST, offsetof(sc_patch_t, layer[L].env_amt), NULL, "st" },            \
    { ID + 12, "Key Track", LAYER_MOD(L), 0, 1, 1, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, layer[L].key_track), NULL, "" },                       \
    { ID + 13, "Filt Attack", LAYER_MOD(L), 0, 5000, 10, AUTOMATABLE, K_MS, offsetof(sc_patch_t, layer[L].env_f.a), NULL, "ms" },                   \
    { ID + 14, "Filt Decay", LAYER_MOD(L), 0, 5000, 300, AUTOMATABLE, K_MS, offsetof(sc_patch_t, layer[L].env_f.d), NULL, "ms" },                   \
    { ID + 15, "Filt Sustain", LAYER_MOD(L), 0, 1, 0.7, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, layer[L].env_f.s), NULL, "" },                     \
    { ID + 16, "Filt Release", LAYER_MOD(L), 0, 5000, 300, AUTOMATABLE, K_MS, offsetof(sc_patch_t, layer[L].env_f.r), NULL, "ms" },                 \
    { ID + 17, "Amp Attack", LAYER_MOD(L), 0, 5000, 5, AUTOMATABLE, K_MS, offsetof(sc_patch_t, layer[L].env_a.a), NULL, "ms" },                     \
    { ID + 18, "Amp Decay", LAYER_MOD(L), 0, 5000, 200, AUTOMATABLE, K_MS, offsetof(sc_patch_t, layer[L].env_a.d), NULL, "ms" },                    \
    { ID + 19, "Amp Sustain", LAYER_MOD(L), 0, 1, 1, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, layer[L].env_a.s), NULL, "" },                        \
    { ID + 20, "Amp Release", LAYER_MOD(L), 0, 5000, 200, AUTOMATABLE, K_MS, offsetof(sc_patch_t, layer[L].env_a.r), NULL, "ms" },                  \
    { ID + 21, "LFO Rate", LAYER_MOD(L), 0, 20, 1, AUTOMATABLE, K_HZ, offsetof(sc_patch_t, layer[L].lfo[0].rate), NULL, "Hz" },                     \
    { ID + 22, "LFO Depth", LAYER_MOD(L), 0, 1, 0.5, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, layer[L].lfo[0].depth_a), NULL, "" },                  \
    { ID + 23, "Pan", LAYER_MOD(L), -1, 1, 0, AUTOMATABLE, K_PAN, offsetof(sc_patch_t, layer[L].pan), NULL, "" }

static const pdef_t PARAMS[] = {
    { 1000, "Volume", "Master", 0, 1, 0.8, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, volume), NULL, "" },
    { 1001, "Polyphony", "Master", 1, 8, 8, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, polyphony), NULL, "" },
    { 1002, "Voice Mode", "Master", 0, 2, 0, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, voice_mode), VM_LABELS, "" },
    { 1003, "Split Point", "Master", 0, 127, 60, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, split), NULL, "note" },
    { 1004, "Limiter", "Master", 0, 1, 1, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, limiter), ONOFF_LABELS, "" },
    { 1005, "Unison Detune", "Master", 0, 1, 0.15, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, unison_detune), NULL, "" },
    { 1006, "Tune", "Master", -12, 12, 0, AUTOMATABLE, K_TUNE, 0, NULL, "st" },
    LAYER(2000, 0),
    LAYER(3000, 1),
    { 4000, "Chorus On", "FX", 0, 1, 0, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, fx.chorus.on), ONOFF_LABELS, "" },
    { 4001, "Chorus Mix", "FX", 0, 1, 0.5, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, fx.chorus.mix), NULL, "" },
    { 4002, "Chorus Rate", "FX", 0, 1, 0.5, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, fx.chorus.rate), NULL, "" },
    { 4003, "Chorus Depth", "FX", 0, 1, 0.6, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, fx.chorus.depth), NULL, "" },
    { 4004, "Delay On", "FX", 0, 1, 0, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, fx.delay.on), ONOFF_LABELS, "" },
    { 4005, "Delay Time", "FX", 0, 1000, 250, AUTOMATABLE, K_MS, offsetof(sc_patch_t, fx.delay.time), NULL, "ms" },
    { 4006, "Delay Feedback", "FX", 0, 1, 0.3, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, fx.delay.feedback), NULL, "" },
    { 4007, "Delay Mix", "FX", 0, 1, 0.2, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, fx.delay.mix), NULL, "" },
    { 4008, "Reverb On", "FX", 0, 1, 0, AUTOMATABLE | CLAP_PARAM_IS_STEPPED, K_I8, offsetof(sc_patch_t, fx.reverb.on), ONOFF_LABELS, "" },
    { 4009, "Reverb Size", "FX", 0, 1, 0.5, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, fx.reverb.size), NULL, "" },
    { 4010, "Reverb Damping", "FX", 0, 1, 0.5, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, fx.reverb.damping), NULL, "" },
    { 4011, "Reverb Mix", "FX", 0, 1, 0.2, AUTOMATABLE, K_Q16, offsetof(sc_patch_t, fx.reverb.mix), NULL, "" },
};
#define N_PARAMS (sizeof PARAMS / sizeof PARAMS[0])

static const pdef_t *find_param(clap_id id)
{
    for (size_t i = 0; i < N_PARAMS; i++)
        if (PARAMS[i].id == id) return &PARAMS[i];
    return NULL;
}

static int32_t get_field32(const sc_patch_t *p, size_t off) { return *(const int32_t *)((const char *)p + off); }
static void set_field32(sc_patch_t *p, size_t off, int32_t v) { *(int32_t *)((char *)p + off) = v; }
static int get_field8(const sc_patch_t *p, size_t off) { return *(const int8_t *)((const char *)p + off); }
static void set_field8(sc_patch_t *p, size_t off, int v) { *(int8_t *)((char *)p + off) = (int8_t)v; }

/* CLAP plain value -> engine field (Q16 unless K_I8). */
static int32_t to_field(int kind, double v)
{
    switch (kind) {
    case K_Q16: case K_SEMI: case K_HZ: case K_PAN: return (int32_t)llround(v * 65536.0); /* cents stay cents Q16 (sc_voice.c divides by 100) */
    case K_CUT96: return (int32_t)llround(v * 65536.0 / 96.0);   /* sc_prep: c_base = 24 st + 96 * cutoff */
    case K_ENVST: return (int32_t)llround(v * 65536.0 / 60.0);   /* sc_prep: kc_env = 60 * env_amt */
    case K_MS: return (int32_t)llround(v * 65536.0 / 1000.0);
    default: return (int32_t)llround(v);                          /* K_I8 */
    }
}

static double to_plain(int kind, int32_t f)
{
    switch (kind) {
    case K_Q16: case K_SEMI: case K_HZ: case K_PAN: return f / 65536.0;
    case K_CUT96: return f / 65536.0 * 96.0;
    case K_ENVST: return f / 65536.0 * 60.0;
    case K_MS: return f / 65536.0 * 1000.0;
    default: return (double)f;                                    /* K_I8 */
    }
}

static void set_param(sc_plugin_t *s, clap_id id, double value)
{
    const pdef_t *d = find_param(id);
    if (!d) return;
    if (value < d->min) value = d->min;
    if (value > d->max) value = d->max;
    if (d->kind == K_TUNE) { s->tune_st = (int32_t)llround(value); return; }
    int32_t f = to_field(d->kind, value);
    if (d->kind == K_I8) set_field8(&s->synth.patch, d->off, (int)f);
    else set_field32(&s->synth.patch, d->off, f);
    sc_post(&s->synth, SC_EV_PATCH, 0, 0);
}

/* ------------------------------------------------------------------ resampler */

static void resampler_reset(sc_plugin_t *s)
{
    s->eng_len = 0;
    s->eng_base = 0;
    s->host_frames = 0;
}

/* Make sure eng[] holds engine frames [eng_base, need). */
static void ensure_engine(sc_plugin_t *s, uint64_t need)
{
    while (s->eng_base + s->eng_len < need) {
        if (s->eng_len + 256 > ENG_CAP) { /* compact: keep the last frames before need */
            uint64_t nb = need - 2;
            if (nb < s->eng_base) nb = s->eng_base;
            uint32_t drop = (uint32_t)(nb - s->eng_base);
            if (drop > s->eng_len) drop = s->eng_len; /* low host rates can jump past the buffer end */
            memmove(s->eng, s->eng + 2 * drop, 2 * (s->eng_len - drop) * sizeof(int32_t));
            s->eng_len -= drop;
            s->eng_base += drop;
        }
        memset(s->eng + 2 * s->eng_len, 0, 2 * 256 * sizeof(int32_t)); /* sc_render adds into out */
        sc_render(&s->synth, s->eng + 2 * s->eng_len, 256);
        s->eng_len += 256;
    }
}

/* Render `n` host frames at the current host_frames position into L/R (R may be NULL for mono out). */
static void render_chunk(sc_plugin_t *s, float *L, float *R, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        uint64_t hp = s->host_frames + i;
        uint64_t ep = hp * SC_FS / s->rate;
        uint32_t frac = (uint32_t)((hp * SC_FS) % s->rate);
        ensure_engine(s, ep + 2);
        uint32_t idx = (uint32_t)(ep - s->eng_base);
        int32_t l0 = s->eng[2 * idx], l1 = s->eng[2 * idx + 2];
        int32_t r0 = s->eng[2 * idx + 1], r1 = s->eng[2 * idx + 3];
        int64_t l = (int64_t)l0 + ((int64_t)(l1 - l0) * frac) / s->rate;
        int64_t r = (int64_t)r0 + ((int64_t)(r1 - r0) * frac) / s->rate;
        L[i] = (float)(l * (1.0 / 32768.0));
        if (R) R[i] = (float)(r * (1.0 / 32768.0));
    }
    /* drop the engine frames the next chunk will not need */
    uint64_t nb = (s->host_frames + n) * SC_FS / s->rate;
    uint32_t drop = (uint32_t)(nb - s->eng_base);
    if (drop > 0 && drop <= s->eng_len) {
        memmove(s->eng, s->eng + 2 * drop, 2 * (s->eng_len - drop) * sizeof(int32_t));
        s->eng_len -= drop;
        s->eng_base = nb;
    }
}

static void render_host(sc_plugin_t *s, float *L, float *R, uint32_t count)
{
    while (count > 0) {
        uint32_t chunk = count;
        if (s->rate < SC_FS) { /* upsampling needs more engine frames per host frame */
            uint64_t maxc = (uint64_t)(ENG_CAP - 8) * s->rate / SC_FS;
            if (maxc < 1) maxc = 1;
            if (chunk > maxc) chunk = (uint32_t)maxc;
        } else if (chunk > 1024) chunk = 1024;
        render_chunk(s, L, R, chunk);
        L += chunk;
        if (R) R += chunk;
        count -= chunk;
        s->host_frames += chunk;
    }
}

/* ------------------------------------------------------------------ events */

/* Raw MIDI bytes (a CLAP_EVENT_MIDI or a webview midi frame): note on/off + pitch bend. */
static void handle_midi(sc_plugin_t *s, const uint8_t *d)
{
    uint8_t st = d[0] & 0xf0;
    if (st == 0x90 && d[2] > 0) {
        int note = d[1] + s->tune_st;
        if (note < 0) note = 0;
        if (note > 127) note = 127;
        sc_note_on(&s->synth, note, (int32_t)(d[2] * 65536.0 / 127.0 + 0.5));
    } else if (st == 0x80 || (st == 0x90 && d[2] == 0)) {
        int note = d[1] + s->tune_st;
        if (note < 0) note = 0;
        if (note > 127) note = 127;
        sc_note_off(&s->synth, note);
    } else if (st == 0xe0) {
        int v = d[1] | (d[2] << 7); /* 0..16383, center 8192 */
        double range = 12.0 * (s->synth.perf.bend_osc / 65536.0);
        sc_pitch_bend(&s->synth, (int32_t)((v - 8192) / 8192.0 * range * 65536.0));
    }
}

static void handle_event(sc_plugin_t *s, const clap_event_header_t *h)
{
    switch (h->type) {
    case CLAP_EVENT_NOTE_ON: {
        const clap_event_note_t *e = (const clap_event_note_t *)h;
        int note = e->key + s->tune_st;
        if (note < 0) note = 0;
        if (note > 127) note = 127;
        sc_note_on(&s->synth, note, (int32_t)(e->velocity * 65536.0 + 0.5));
        break;
    }
    case CLAP_EVENT_NOTE_OFF:
    case CLAP_EVENT_NOTE_CHOKE: {
        const clap_event_note_t *e = (const clap_event_note_t *)h;
        int note = e->key + s->tune_st;
        if (note < 0) note = 0;
        if (note > 127) note = 127;
        sc_note_off(&s->synth, note);
        break;
    }
    case CLAP_EVENT_PARAM_VALUE: {
        const clap_event_param_value_t *e = (const clap_event_param_value_t *)h;
        set_param(s, e->param_id, e->value);
        break;
    }
    case CLAP_EVENT_MIDI: {
        const clap_event_midi_t *m = (const clap_event_midi_t *)h;
        handle_midi(s, m->data);
        break;
    }
    default:
        break;
    }
}

/* ------------------------------------------------------------------ plugin vtable */

static bool sc_plugin_init(const clap_plugin_t *plugin)
{
    sc_plugin_t *s = plugin->plugin_data;
    sc_patch_t patch;
    sc_preset_load(0, &patch); /* factory preset 0 */
    sc_init(&s->synth, &patch); /* the engine's sc_init (this file's plugin init is sc_plugin_init) */
    s->tune_st = 0;
    s->rate = SC_FS;
    s->active = false;
    resampler_reset(s);
    s->gui_created = false;
    s->gui_open = false;
    s->host_webview = (s->host && s->host->get_extension)
        ? (const clap_host_webview_t *)s->host->get_extension(s->host, CLAP_EXT_WEBVIEW)
        : NULL;
    return true;
}

static void sc_destroy(const clap_plugin_t *plugin)
{
    free(plugin->plugin_data);
}

static bool sc_activate(const clap_plugin_t *plugin, double sample_rate, uint32_t min_frames_count, uint32_t max_frames_count)
{
    (void)min_frames_count;
    (void)max_frames_count;
    sc_plugin_t *s = plugin->plugin_data;
    if (sample_rate < 1000.0) return false;
    s->rate = (uint32_t)(sample_rate + 0.5);
    s->active = true;
    resampler_reset(s);
    return true;
}

static void sc_deactivate(const clap_plugin_t *plugin)
{
    sc_plugin_t *s = plugin->plugin_data;
    s->active = false;
}

static bool sc_start_processing(const clap_plugin_t *plugin) { (void)plugin; return true; }
static void sc_stop_processing(const clap_plugin_t *plugin) { (void)plugin; }

static void sc_reset(const clap_plugin_t *plugin)
{
    sc_plugin_t *s = plugin->plugin_data;
    sc_patch_t tmp = s->synth.patch; /* sc_init zeroes the synth first, so copy the patch out */
    sc_init(&s->synth, &tmp);
    resampler_reset(s);
}

static clap_process_status sc_process(const clap_plugin_t *plugin, const clap_process_t *proc)
{
    sc_plugin_t *s = plugin->plugin_data;
    uint32_t n = proc->frames_count;
    if (!s->active || proc->audio_outputs_count < 1 || !proc->audio_outputs[0].data32) return CLAP_PROCESS_ERROR;
    float **out = proc->audio_outputs[0].data32;
    uint32_t nch = proc->audio_outputs[0].channel_count;
    float *L = nch > 0 ? out[0] : NULL;
    float *R = nch > 1 ? out[1] : L;
    if (!L) return CLAP_PROCESS_ERROR;

    /* apply events at their sample offset: render up to the event, handle it, continue */
    uint32_t nev = proc->in_events->size(proc->in_events);
    uint32_t pos = 0;
    for (uint32_t i = 0; i < nev; i++) {
        const clap_event_header_t *h = proc->in_events->get(proc->in_events, i);
        if (h->time > pos && h->time < n) {
            render_host(s, L + pos, R ? R + pos : NULL, h->time - pos);
            pos = h->time;
        }
        handle_event(s, h);
    }
    if (pos < n) render_host(s, L + pos, R ? R + pos : NULL, n - pos);
    return CLAP_PROCESS_CONTINUE;
}

/* the extension vtables are defined below; sc_get_extension hands them out */
static const clap_plugin_params_t sc_params_ext;
static const clap_plugin_state_t sc_state_ext;
static const clap_plugin_audio_ports_t sc_audio_ports_ext;
static const clap_plugin_note_ports_t sc_note_ports_ext;
static const clap_plugin_latency_t sc_latency_ext;
static const clap_plugin_tail_t sc_tail_ext;
static const clap_plugin_gui_t sc_gui_ext;
static const clap_plugin_webview_t sc_webview_ext;

static const void *sc_get_extension(const clap_plugin_t *plugin, const char *id)
{
    (void)plugin;
    if (!strcmp(id, "clap.params")) return &sc_params_ext;
    if (!strcmp(id, "clap.state")) return &sc_state_ext;
    if (!strcmp(id, "clap.audio-ports")) return &sc_audio_ports_ext;
    if (!strcmp(id, "clap.note-ports")) return &sc_note_ports_ext;
    if (!strcmp(id, "clap.latency")) return &sc_latency_ext;
    if (!strcmp(id, "clap.tail")) return &sc_tail_ext;
    if (!strcmp(id, CLAP_EXT_GUI)) return &sc_gui_ext;
    if (!strcmp(id, CLAP_EXT_WEBVIEW)) return &sc_webview_ext;
    return NULL;
}

static void sc_on_main_thread(const clap_plugin_t *plugin) { (void)plugin; }

/* ------------------------------------------------------------------ params ext */

static uint32_t sc_params_count(const clap_plugin_t *plugin) { (void)plugin; return (uint32_t)N_PARAMS; }

static bool sc_params_get_info(const clap_plugin_t *plugin, uint32_t index, clap_param_info_t *info)
{
    (void)plugin;
    if (index >= N_PARAMS || !info) return false;
    const pdef_t *d = &PARAMS[index];
    memset(info, 0, sizeof *info);
    info->id = d->id;
    info->flags = d->flags;
    info->cookie = NULL;
    strncpy(info->name, d->name, CLAP_NAME_SIZE - 1);
    strncpy(info->module, d->module, CLAP_PATH_SIZE - 1);
    info->min_value = d->min;
    info->max_value = d->max;
    info->default_value = d->def;
    return true;
}

/* The CLAP plain value of a parameter in the current patch. */
static double get_plain(sc_plugin_t *s, const pdef_t *d)
{
    if (d->kind == K_TUNE) return (double)s->tune_st;
    int32_t f = (d->kind == K_I8) ? get_field8(&s->synth.patch, d->off) : get_field32(&s->synth.patch, d->off);
    return to_plain(d->kind, f);
}

static bool sc_params_get_value(const clap_plugin_t *plugin, clap_id id, double *out)
{
    sc_plugin_t *s = plugin->plugin_data;
    const pdef_t *d = find_param(id);
    if (!d || !out) return false;
    *out = get_plain(s, d);
    return true;
}

static bool sc_params_value_to_text(const clap_plugin_t *plugin, clap_id id, double value, char *buf, uint32_t size)
{
    (void)plugin;
    const pdef_t *d = find_param(id);
    if (!d || !buf || size == 0) return false;
    if (d->labels) {
        int i = (int)llround(value);
        if (i >= 0 && d->labels[i]) { snprintf(buf, size, "%s", d->labels[i]); return true; }
    }
    if (d->unit[0]) snprintf(buf, size, "%.3f %s", value, d->unit);
    else snprintf(buf, size, "%.3f", value);
    return true;
}

static bool sc_params_text_to_value(const clap_plugin_t *plugin, clap_id id, const char *text, double *out)
{
    (void)plugin;
    const pdef_t *d = find_param(id);
    if (!d || !text || !out) return false;
    char *end;
    double v = strtod(text, &end);
    if (end == text) return false;
    if (v < d->min) v = d->min;
    if (v > d->max) v = d->max;
    *out = v;
    return true;
}

static void sc_params_flush(const clap_plugin_t *plugin, const clap_input_events_t *in, const clap_output_events_t *out)
{
    (void)out;
    sc_plugin_t *s = plugin->plugin_data;
    uint32_t n = in->size(in);
    for (uint32_t i = 0; i < n; i++) {
        const clap_event_header_t *h = in->get(in, i);
        if (h->type == CLAP_EVENT_PARAM_VALUE) {
            const clap_event_param_value_t *e = (const clap_event_param_value_t *)h;
            set_param(s, e->param_id, e->value);
        }
    }
}

static const clap_plugin_params_t sc_params_ext = {
    sc_params_count, sc_params_get_info, sc_params_get_value,
    sc_params_value_to_text, sc_params_text_to_value, sc_params_flush,
};

/* ------------------------------------------------------------------ state ext */

typedef struct { uint32_t magic, version, patch_size, perf_size; } state_hdr_t;
#define STATE_MAGIC 0x53435354u /* "SCST" */
#define STATE_VERSION 1u

static bool sc_state_save(const clap_plugin_t *plugin, const clap_ostream_t *stream)
{
    sc_plugin_t *s = plugin->plugin_data;
    state_hdr_t hdr = { STATE_MAGIC, STATE_VERSION, (uint32_t)sizeof(sc_patch_t), (uint32_t)sizeof(sc_perf_t) };
    uint8_t buf[sizeof(state_hdr_t) + sizeof(sc_patch_t) + sizeof(sc_perf_t)];
    memcpy(buf, &hdr, sizeof hdr);
    memcpy(buf + sizeof hdr, &s->synth.patch, sizeof(sc_patch_t));
    memcpy(buf + sizeof hdr + sizeof(sc_patch_t), &s->synth.perf, sizeof(sc_perf_t));
    return stream->write(stream, buf, sizeof buf) == (int64_t)sizeof buf;
}

static bool read_full(const clap_istream_t *stream, uint8_t *buf, uint64_t size)
{
    uint64_t got = 0;
    while (got < size) {
        int64_t r = stream->read(stream, buf + got, size - got);
        if (r <= 0) return false;
        got += (uint64_t)r;
    }
    return true;
}

static bool sc_state_load(const clap_plugin_t *plugin, const clap_istream_t *stream)
{
    sc_plugin_t *s = plugin->plugin_data;
    state_hdr_t hdr;
    if (!read_full(stream, (uint8_t *)&hdr, sizeof hdr)) return false;
    if (hdr.magic != STATE_MAGIC || hdr.version != STATE_VERSION
        || hdr.patch_size != sizeof(sc_patch_t) || hdr.perf_size != sizeof(sc_perf_t))
        return false;
    if (!read_full(stream, (uint8_t *)&s->synth.patch, sizeof(sc_patch_t))) return false;
    if (!read_full(stream, (uint8_t *)&s->synth.perf, sizeof(sc_perf_t))) return false;
    sc_reprep(&s->synth);
    sc_post(&s->synth, SC_EV_PATCH, 0, 0);
    return true;
}

static const clap_plugin_state_t sc_state_ext = { sc_state_save, sc_state_load };

/* ------------------------------------------------------------------ ports ext */

static uint32_t sc_audio_ports_count(const clap_plugin_t *plugin, bool is_input)
{
    (void)plugin;
    (void)is_input;
    return 1; /* one stereo in (unused by the instrument), one stereo out */
}

static bool sc_audio_ports_get(const clap_plugin_t *plugin, uint32_t index, bool is_input, clap_audio_port_info_t *info)
{
    (void)plugin;
    if (index != 0 || !info) return false;
    memset(info, 0, sizeof *info);
    info->id = 0;
    strncpy(info->name, is_input ? "Audio In (unused)" : "Audio Out", CLAP_NAME_SIZE - 1);
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}

static const clap_plugin_audio_ports_t sc_audio_ports_ext = { sc_audio_ports_count, sc_audio_ports_get };

static uint32_t sc_note_ports_count(const clap_plugin_t *plugin, bool is_input)
{
    (void)plugin;
    return is_input ? 1 : 0;
}

static bool sc_note_ports_get(const clap_plugin_t *plugin, uint32_t index, bool is_input, clap_note_port_info_t *info)
{
    (void)plugin;
    if (index != 0 || !is_input || !info) return false;
    memset(info, 0, sizeof *info);
    info->id = 0;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    strncpy(info->name, "Note In", CLAP_NAME_SIZE - 1);
    return true;
}

static const clap_plugin_note_ports_t sc_note_ports_ext = { sc_note_ports_count, sc_note_ports_get };

/* ------------------------------------------------------------------ latency / tail ext */

static uint32_t sc_latency_get(const clap_plugin_t *plugin)
{
    sc_plugin_t *s = plugin->plugin_data;
    uint32_t rate = s->active ? s->rate : SC_FS;
    if (!s->synth.patch.limiter) return 0; /* the limiter's look-ahead delays the audio by 256 engine samples */
    return (uint32_t)(256.0 * rate / SC_FS + 0.5);
}

static const clap_plugin_latency_t sc_latency_ext = { sc_latency_get };

static uint32_t sc_tail_get(const clap_plugin_t *plugin)
{
    sc_plugin_t *s = plugin->plugin_data;
    uint32_t rate = s->active ? s->rate : SC_FS;
    return (uint32_t)(3.0 * rate); /* the reverb's longest decay, roughly */
}

static const clap_plugin_tail_t sc_tail_ext = { sc_tail_get };

/* ------------------------------------------------------------------ gui + webview ext */

/* The bundle's editor page, served by the host from the bundle directory. */
#define WEBVIEW_URI "ui/index.html"
#define GUI_WIDTH 760
#define GUI_HEIGHT 560

static bool sc_gui_is_api_supported(const clap_plugin_t *plugin, const char *api, bool is_floating)
{
    (void)plugin;
    return api && !strcmp(api, CLAP_WINDOW_API_WEBVIEW) && !is_floating;
}

static bool sc_gui_get_preferred_api(const clap_plugin_t *plugin, const char **api, bool *is_floating)
{
    (void)plugin;
    if (!api || !is_floating) return false;
    *api = CLAP_WINDOW_API_WEBVIEW;
    *is_floating = false;
    return true;
}

static bool sc_gui_create(const clap_plugin_t *plugin, const char *api, bool is_floating)
{
    sc_plugin_t *s = plugin->plugin_data;
    if (!api || strcmp(api, CLAP_WINDOW_API_WEBVIEW) || is_floating) return false;
    s->gui_created = true;
    return true;
}

static void sc_gui_destroy(const clap_plugin_t *plugin)
{
    sc_plugin_t *s = plugin->plugin_data;
    s->gui_created = false;
    s->gui_open = false;
}

static bool sc_gui_set_scale(const clap_plugin_t *plugin, double scale)
{
    (void)plugin; (void)scale;
    return false; /* webview uses logical pixels */
}

static bool sc_gui_get_size(const clap_plugin_t *plugin, uint32_t *width, uint32_t *height)
{
    sc_plugin_t *s = plugin->plugin_data;
    if (!s->gui_created || !width || !height) return false;
    *width = GUI_WIDTH;
    *height = GUI_HEIGHT;
    return true;
}

static bool sc_gui_can_resize(const clap_plugin_t *plugin) { (void)plugin; return false; }

static bool sc_gui_get_resize_hints(const clap_plugin_t *plugin, clap_gui_resize_hints_t *hints)
{
    (void)plugin; (void)hints;
    return false;
}

static bool sc_gui_adjust_size(const clap_plugin_t *plugin, uint32_t *width, uint32_t *height)
{
    (void)plugin; (void)width; (void)height;
    return false;
}

static bool sc_gui_set_size(const clap_plugin_t *plugin, uint32_t width, uint32_t height)
{
    (void)plugin; (void)width; (void)height;
    return false;
}

static bool sc_gui_set_parent(const clap_plugin_t *plugin, const clap_window_t *window)
{
    (void)plugin;
    return window && window->api && !strcmp(window->api, CLAP_WINDOW_API_WEBVIEW);
}

static bool sc_gui_set_transient(const clap_plugin_t *plugin, const clap_window_t *window)
{
    (void)plugin; (void)window;
    return false;
}

static void sc_gui_suggest_title(const clap_plugin_t *plugin, const char *title)
{
    (void)plugin; (void)title;
}

static bool sc_gui_show(const clap_plugin_t *plugin)
{
    sc_plugin_t *s = plugin->plugin_data;
    if (!s->gui_created) return false;
    s->gui_open = true;
    return true;
}

static bool sc_gui_hide(const clap_plugin_t *plugin)
{
    sc_plugin_t *s = plugin->plugin_data;
    s->gui_open = false;
    return true;
}

static const clap_plugin_gui_t sc_gui_ext = {
    sc_gui_is_api_supported, sc_gui_get_preferred_api, sc_gui_create, sc_gui_destroy,
    sc_gui_set_scale, sc_gui_get_size, sc_gui_can_resize, sc_gui_get_resize_hints,
    sc_gui_adjust_size, sc_gui_set_size, sc_gui_set_parent, sc_gui_set_transient,
    sc_gui_suggest_title, sc_gui_show, sc_gui_hide,
};

/* --- webview frames (little endian: u8 type, u8 flags, u16 reserved, payload; wasm is LE) --- */

enum { F_HELLO = 1, F_SNAPSHOT = 2, F_PARAM = 3, F_GESTURE = 4, F_STATE = 5, F_STREAM = 6, F_RESIZE = 7, F_MIDI = 8, F_PARAM_INFO = 64, F_PRESETS = 65 };

static uint8_t *fw_hdr(uint8_t *p, uint8_t type) { *p++ = type; *p++ = 0; *p++ = 0; *p++ = 0; return p; }
static uint8_t *fw_u16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); return p + 2; }
static uint8_t *fw_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); return p + 4; }
static uint8_t *fw_f64(uint8_t *p, double v) { memcpy(p, &v, 8); return p + 8; }
static uint8_t *fw_str(uint8_t *p, const char *s) /* u16 length + bytes, no NUL */
{
    size_t n = strlen(s);
    if (n > 0xffff) n = 0xffff;
    p = fw_u16(p, (uint16_t)n);
    memcpy(p, s, n);
    return p + n;
}

static bool webview_send(sc_plugin_t *s, uint32_t total_len)
{
    if (!s->gui_open || !s->host_webview || !s->host_webview->send) return false;
    return s->host_webview->send(s->host, s->frame, total_len);
}

static double param_norm(const pdef_t *d, double plain)
{
    double n = (plain - d->min) / (d->max - d->min);
    if (n < 0) n = 0;
    if (n > 1) n = 1;
    return n;
}

/* Port-own frame 64: everything the page needs to build its controls. */
static uint32_t build_param_info(sc_plugin_t *s)
{
    uint8_t *p = fw_hdr(s->frame, F_PARAM_INFO);
    p = fw_u32(p, (uint32_t)N_PARAMS);
    for (size_t i = 0; i < N_PARAMS; i++) {
        const pdef_t *d = &PARAMS[i];
        p = fw_u32(p, d->id);
        p = fw_u32(p, d->flags);
        p = fw_f64(p, d->min);
        p = fw_f64(p, d->max);
        p = fw_f64(p, d->def);
        p = fw_str(p, d->name);
        p = fw_str(p, d->module);
        p = fw_str(p, d->unit);
        uint16_t nl = 0;
        if (d->labels) while (d->labels[nl]) nl++;
        p = fw_u16(p, nl);
        for (uint16_t j = 0; j < nl; j++) p = fw_str(p, d->labels[j]);
    }
    return (uint32_t)(p - s->frame);
}

/* Port-own frame 65: the engine's 80 factory patches (40 original ROM PRESETS + 40 MEMORIES),
 * as names. The page sends the same type back with u32 index to load one. */
static uint32_t build_presets(sc_plugin_t *s)
{
    uint8_t *p = fw_hdr(s->frame, F_PRESETS);
    p = fw_u32(p, SC_N_PRESETS);
    for (unsigned i = 0; i < SC_N_PRESETS; i++)
        p = fw_str(p, sc_preset_name(i));
    return (uint32_t)(p - s->frame);
}

/* Snapshot frame: all parameters, normalised 0..1, no state blob (the page does not edit state). */
static uint32_t build_snapshot(sc_plugin_t *s)
{
    uint8_t *p = fw_hdr(s->frame, F_SNAPSHOT);
    p = fw_u32(p, (uint32_t)N_PARAMS);
    for (size_t i = 0; i < N_PARAMS; i++) {
        const pdef_t *d = &PARAMS[i];
        p = fw_u32(p, d->id);
        p = fw_f64(p, param_norm(d, get_plain(s, d)));
    }
    p = fw_u32(p, 0); /* stateSize */
    return (uint32_t)(p - s->frame);
}

static bool sc_webview_receive(const clap_plugin_t *plugin, const void *buffer, uint32_t size)
{
    sc_plugin_t *s = plugin->plugin_data;
    if (!buffer || size < 4) return false;
    const uint8_t *p = (const uint8_t *)buffer + 4;
    const uint8_t *end = (const uint8_t *)buffer + size;
    switch (((const uint8_t *)buffer)[0]) {
    case F_HELLO:
        if (end - p < 4) return false;
        if (!webview_send(s, build_param_info(s))) return false;
        if (!webview_send(s, build_presets(s))) return false;
        return webview_send(s, build_snapshot(s));
    case F_PRESETS: { /* u32 index: load a factory patch, then push a fresh snapshot */
        if (end - p < 4) return false;
        uint32_t index;
        memcpy(&index, p, 4);
        sc_preset_load(index, &s->synth.patch);
        sc_reprep(&s->synth);
        sc_post(&s->synth, SC_EV_PATCH, 0, 0);
        return webview_send(s, build_snapshot(s));
    }
    case F_PARAM: { /* u32 id, f64 normalised value */
        if (end - p < 12) return false;
        clap_id id;
        double norm;
        memcpy(&id, p, 4);
        memcpy(&norm, p + 4, 8);
        const pdef_t *d = find_param(id);
        if (!d) return true;
        set_param(s, id, d->min + norm * (d->max - d->min));
        return true;
    }
    case F_GESTURE: /* u32 id, u8 begin: automation bookkeeping is the host's business */
        return true;
    case F_MIDI: { /* 1..3 raw MIDI bytes, played like a CLAP_EVENT_MIDI */
        uint32_t n = (uint32_t)(end - p);
        if (n < 1 || n > 3) return true;
        handle_midi(s, p);
        return true;
    }
    default:
        return true;
    }
}

static int32_t sc_webview_get_uri(const clap_plugin_t *plugin, char *uri, uint32_t capacity)
{
    (void)plugin;
    const uint32_t len = (uint32_t)sizeof(WEBVIEW_URI); /* includes the NUL */
    if (uri && capacity > 0) {
        uint32_t n = len < capacity ? len : capacity;
        memcpy(uri, WEBVIEW_URI, n - 1);
        uri[n - 1] = 0;
    }
    return (int32_t)len;
}

static bool sc_webview_get_resource(const clap_plugin_t *plugin, const char *path, char *mime, uint32_t mime_capacity, const clap_ostream_t *data_stream)
{
    (void)plugin; (void)path; (void)mime; (void)mime_capacity; (void)data_stream;
    return false; /* the host serves the bundle's files itself */
}

static const clap_plugin_webview_t sc_webview_ext = {
    sc_webview_get_uri, sc_webview_get_resource, sc_webview_receive,
};

/* ------------------------------------------------------------------ factory / entry */

static const char *const FEATURES[] = {
    CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, CLAP_PLUGIN_FEATURE_STEREO, NULL,
};

static const clap_plugin_descriptor_t DESC = {
    CLAP_VERSION_INIT,
    CLAP_ID,
    PLUGIN_NAME,
    "Joakim Eriksson",
    "https://github.com/joakimeriksson/scintilla-fm1",
    "", "",
    PLUGIN_VERSION,
    "Elka Synthex emulation (the M-VAVE FM-1 firmware engine) as a CLAP instrument",
    FEATURES,
};

static uint32_t factory_get_plugin_count(const clap_plugin_factory_t *factory) { (void)factory; return 1; }

static const clap_plugin_descriptor_t *factory_get_plugin_descriptor(const clap_plugin_factory_t *factory, uint32_t index)
{
    (void)factory;
    return index == 0 ? &DESC : NULL;
}

static const clap_plugin_t *factory_create_plugin(const clap_plugin_factory_t *factory, const clap_host_t *host, const char *plugin_id)
{
    (void)factory;
    if (!plugin_id || strcmp(plugin_id, CLAP_ID)) return NULL;
    sc_plugin_t *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->plugin.desc = &DESC;
    s->plugin.plugin_data = s;
    s->plugin.init = sc_plugin_init;
    s->plugin.destroy = sc_destroy;
    s->plugin.activate = sc_activate;
    s->plugin.deactivate = sc_deactivate;
    s->plugin.start_processing = sc_start_processing;
    s->plugin.stop_processing = sc_stop_processing;
    s->plugin.reset = sc_reset;
    s->plugin.process = sc_process;
    s->plugin.get_extension = sc_get_extension;
    s->plugin.on_main_thread = sc_on_main_thread;
    s->host = host;
    return &s->plugin;
}

static const clap_plugin_factory_t FACTORY = {
    factory_get_plugin_count, factory_get_plugin_descriptor, factory_create_plugin,
};

static bool entry_init(const char *plugin_path) { (void)plugin_path; return true; }
static void entry_deinit(void) {}
static const void *entry_get_factory(const char *factory_id)
{
    return (factory_id && !strcmp(factory_id, CLAP_PLUGIN_FACTORY_ID)) ? &FACTORY : NULL;
}

/* exported via -Wl,--export=clap_entry, like the kit's DSP modules */
const clap_plugin_entry_t clap_entry = { CLAP_VERSION_INIT, entry_init, entry_deinit, entry_get_factory };
