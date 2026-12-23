#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "apo_engine.h"
#include "config_format.h"
#include "eq_modes.h"
#include "loudness.h"
#include "preset_utils.h"
#include "presets_logic.h"
#include "update_check.h"
#include "connectors.h"
#include "mixer_logic.h"
#include "spectrum_logic.h"
#include "diagnostics_logic.h"
#include "flat_fallback.h"
#include "tray_logic.h"
#include "accessibility_logic.h"
#include "hit_test.h"
#include "app_version.h"
#include "ui_theme.h"
#include "list_logic.h"
#include "window_fit.h"
#include "recordings_logic.h"

static const double kTwoPi = 6.28318530717958647692;
static int g_failures = 0;

static void check(bool ok, const char* name, double value)
{
    printf("%s %s (%.6g)\n", ok ? "PASS" : "FAIL", name, value);
    if (!ok)
        g_failures++;
}

static std::vector<float> sine(double hz, double sr, int channels, unsigned frames)
{
    std::vector<float> v((size_t)frames * channels);
    for (size_t i = 0; i < v.size(); i++)
        v[i] = (float)(0.1 * std::sin(kTwoPi * hz * (double)(i / channels) / sr));
    return v;
}

// Steady-state gain at one frequency, measured over the last second.
static double gain_db(const LightEqConfig& cfg, double hz)
{
    const unsigned sr = 48000, frames = 2 * sr;
    EqEngine eng;
    if (!eng.init(cfg, sr, 1))
        return NAN;
    std::vector<float> in = sine(hz, sr, 1, frames), out(frames);
    eng.process(out.data(), in.data(), frames);
    double a = 0.0, b = 0.0;
    for (unsigned i = sr; i < frames; i++) {
        double w = kTwoPi * hz * i / sr;
        a += out[i] * std::sin(w);
        b += out[i] * std::cos(w);
    }
    return 20.0 * std::log10(2.0 * std::sqrt(a * a + b * b) / sr / 0.1);
}

// Highest absolute output sample, or -1 if any sample is not finite.
static double peak(const LightEqConfig& cfg, double sr, float bad_sample = 0.0f)
{
    EqEngine eng;
    if (!eng.init(cfg, sr, 2))
        return -1.0;
    const unsigned frames = 48000;
    std::vector<float> in = sine(sr / 100.0, sr, 2, frames), out(in.size());
    if (bad_sample != 0.0f)
        in[2000] = bad_sample;
    eng.process(out.data(), in.data(), frames);
    double p = 0.0;
    for (float v : out) {
        if (!std::isfinite(v))
            return -1.0;
        p = std::fmax(p, std::fabs(v));
    }
    return p;
}

static bool load_text(const char* text, LightEqConfig* cfg)
{
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, dir) || !GetTempFileNameW(dir, L"leq", 0, path))
        return false;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"wb") != 0 || !f)
        return false;
    fputs(text, f);
    fclose(f);
    bool ok = load_lighteq_config(path, cfg);
    DeleteFileW(path);
    return ok;
}

static void run_checks()
{
    const LightEqConfig flat = default_lighteq_config();
    for (double hz : { 31.0, 100.0, 1000.0, 10000.0 }) {
        double g = gain_db(flat, hz);
        check(std::fabs(g) < 0.05, "flat curve is 0 dB", g);
    }
    {
        EqEngine eng;
        const unsigned frames = 4800;
        std::vector<float> in = sine(440.0, 48000.0, 2, frames), out(in.size());
        bool ok = eng.init(flat, 48000.0, 2);
        eng.process(out.data(), in.data(), frames);
        const size_t delay = (size_t)eng.latency_samples() * 2;
        bool same = ok && eng.latency_samples() == 127 && delay > 0;
        for (size_t i = delay; same && i < out.size(); i++)
            same = out[i] == in[i - delay];
        check(same, "flat curve keeps latency and passes audio", (double)eng.latency_samples());
    }

    LightEqConfig cfg = flat;
    for (EqBand& b : cfg.bands)
        if (b.freq == 1000.0)
            b.gain = 6.0;
    double g = gain_db(cfg, 1000.0);
    check(std::fabs(g - 6.0) < 0.2, "+6 dB band at 1 kHz", g);
    g = gain_db(cfg, 100.0);
    check(std::fabs(g) < 0.1, "+6 dB band leaves 100 Hz alone", g);

    // Four pulses must come out as four delayed copies of the response to one pulse.
    cfg = flat;
    for (size_t i = 0; i < cfg.bands.size(); i++)
        cfg.bands[i].gain = i % 2 ? 6.0 : -6.0;
    {
        const unsigned at[] = { 0, 100, 1000, 5003 }, frames = 24000;
        const float height[] = { 0.5f, -0.25f, 0.3f, 0.2f };
        std::vector<float> one(frames), four(frames), h(frames), out(frames);
        one[0] = 1.0f;
        for (int i = 0; i < 4; i++)
            four[at[i]] = height[i];
        EqEngine a, b;
        bool ok = a.init(cfg, 48000.0, 1) && b.init(cfg, 48000.0, 1);
        a.process(h.data(), one.data(), frames);
        b.process(out.data(), four.data(), frames);
        double worst = ok ? 0.0 : 1.0;
        for (unsigned n = 0; n < frames; n++) {
            double want = 0.0;
            for (int i = 0; i < 4; i++)
                if (n >= at[i])
                    want += height[i] * h[n - at[i]];
            worst = std::max(worst, std::fabs(out[n] - want));
        }
        check(worst < 1e-6, "graphic EQ convolves across blocks", worst);
        check(h[126] == 0.0f && std::fabs(h[127]) > 0.1f, "graphic EQ keeps the 127-sample latency", h[127]);
    }

    cfg = flat;
    cfg.preamp_db = -12.0;
    g = gain_db(cfg, 1000.0);
    check(std::fabs(g + 12.0) < 0.05, "-12 dB preamp", g);

    cfg = flat;
    cfg.lowshelf_gain_db = 6.0;
    g = gain_db(cfg, 20.0);
    check(g > 5.5 && g < 6.2, "+6 dB low shelf at 20 Hz", g);

    // Extreme values reach the engine directly, without the config parser.
    cfg = flat;
    cfg.preamp_db = 1e5;
    double p = peak(cfg, 48000.0);
    check(p > 0.0 && p < 3.3, "huge preamp is limited to +30 dB", p);
    cfg = flat;
    cfg.lowshelf_fc = 30000.0;
    cfg.lowshelf_gain_db = 1e4;
    p = peak(cfg, 48000.0);
    check(p > 0.0 && p < 1.1, "extreme low shelf stays stable", p);
    p = peak(cfg, 400.0);
    check(p > 0.0 && p < 1.1, "low shelf near Nyquist stays stable", p);
    cfg = flat;
    cfg.bands[5].gain = 1e4;
    p = peak(cfg, 48000.0);
    check(p >= 0.0, "extreme band gain stays finite", p);
    cfg = flat;
    cfg.preamp_db = NAN;
    p = peak(cfg, 48000.0);
    check(p > 0.09 && p < 0.11, "NaN preamp falls back to 0 dB", p);
    cfg = flat;
    cfg.lowshelf_gain_db = 6.0;
    p = peak(cfg, 48000.0, NAN);
    check(p > 0.0 && p < 0.3, "NaN input does not poison the filters", p);
    p = peak(cfg, 48000.0, INFINITY);
    check(p > 0.0 && p < 0.3, "Inf input does not poison the filters", p);

    cfg = flat;
    cfg.enabled = false;
    EqEngine eng;
    const unsigned frames = 4800;
    std::vector<float> in = sine(440.0, 48000.0, 2, frames), out(in.size());
    bool same = eng.init(cfg, 48000.0, 2);
    eng.process(out.data(), in.data(), frames);
    const size_t delay = (size_t)eng.latency_samples() * 2;
    for (size_t i = delay; i < out.size(); i++)
        same = same && out[i] == in[i - delay];
    check(same, "bypass equals delayed input", (double)eng.latency_samples());

    bool ok = load_text("preamp_db=60\nlowshelf_fc=30000\nlowshelf_gain_db=-99\ngraphic_eq=1000:99\n", &cfg);
    check(ok && cfg.preamp_db == kPreampMax && cfg.lowshelf_fc == kBassFreqMax &&
          cfg.lowshelf_gain_db == kBassGainMin && cfg.bands.size() == 1 &&
          cfg.bands[0].gain == kBandMax, "parser clamps out-of-range values", cfg.preamp_db);
    ok = load_text("preamp_db=-5.5\nlowshelf_fc=65\nlowshelf_gain_db=7.5\n", &cfg);
    check(ok && cfg.preamp_db == -5.5 && cfg.lowshelf_fc == 65.0 && cfg.lowshelf_gain_db == 7.5,
          "parser keeps valid values", cfg.preamp_db);
    for (const char* bad : { "preamp_db=abc\n", "preamp_db=nan\n", "lowshelf_fc=0\n",
                             "enabled=maybe\n", "graphic_eq=1000\n", "no equals sign\n" })
        check(!load_text(bad, &cfg), "parser rejects invalid config", 0.0);

    ok = load_text("limiter_enabled=1\nlimiter_ceiling_db=-6\nlimiter_release_ms=100\n", &cfg);
    check(ok && cfg.limiter_enabled && cfg.limiter_ceiling_db == -6.0 &&
          cfg.limiter_release_ms == 100.0, "parser reads limiter settings", 0);
    ok = load_text("preamp_db=0\n", &cfg);
    check(ok && !cfg.limiter_enabled && cfg.limiter_ceiling_db == -1.0 &&
          cfg.limiter_release_ms == 0.0, "limiter defaults: off, -1 dB, automatic", 0);
    ok = load_text("limiter_enabled=0\nlimiter_ceiling_db=-99\nlimiter_release_ms=-5\n", &cfg);
    check(ok && !cfg.limiter_enabled && cfg.limiter_ceiling_db == kLimiterCeilingMin &&
          cfg.limiter_release_ms == kLimiterReleaseMin, "parser clamps limiter settings", 0);

    {
        // Limiter: ceiling, linked channels, passthrough below ceiling and latency.
        LightEqConfig lim = default_lighteq_config();
        lim.limiter_enabled = true;
        lim.limiter_ceiling_db = -6.0;
        lim.limiter_release_ms = 50.0;
        EqEngine eng;
        const unsigned sr = 48000, frames = 24000;
        bool ok_init = eng.init(lim, sr, 2);
        std::vector<float> in(frames * 2), out(frames * 2);
        for (unsigned i = 0; i < frames; i++) {
            float v = (float)(0.9 * std::sin(kTwoPi * 440.0 * i / sr));
            in[2 * i] = v;
            in[2 * i + 1] = v * 0.5f;
        }
        eng.process(out.data(), in.data(), frames);
        const double ceiling = std::pow(10.0, -6.0 / 20.0);
        double max_out = 0.0, ratio_err = 0.0;
        for (unsigned i = 2000; i < frames; i++) {
            double l = std::fabs(out[2 * i]);
            double r = std::fabs(out[2 * i + 1]);
            if (l > max_out) max_out = l;
            if (l > 0.01)
                ratio_err = std::fmax(ratio_err, std::fabs(r - 0.5 * l));
        }
        check(ok_init && max_out <= ceiling * 1.001 && max_out > ceiling * 0.5,
              "limiter holds output below ceiling", max_out);
        check(ratio_err < 1e-4, "limiter applies shared gain to both channels", ratio_err);
        check(eng.latency_samples() == 127 + 144, "limiter adds 3 ms lookahead latency",
              (double)eng.latency_samples());

        LightEqConfig pass = lim;
        pass.limiter_ceiling_db = -1.0;
        EqEngine eng2;
        std::vector<float> in_q(frames * 2), out_q(frames * 2);
        for (unsigned i = 0; i < frames; i++) {
            float v = (float)(0.1 * std::sin(kTwoPi * 440.0 * i / sr));
            in_q[2 * i] = v;
            in_q[2 * i + 1] = -v;
        }
        bool ok2 = eng2.init(pass, sr, 2);
        eng2.process(out_q.data(), in_q.data(), frames);
        const size_t delay = (size_t)eng2.latency_samples() * 2;
        double max_diff = 0.0;
        for (size_t i = delay; i < out_q.size(); i++)
            max_diff = std::fmax(max_diff, std::fabs(out_q[i] - in_q[i - delay]));
        check(ok2 && max_diff < 1e-6, "limiter passes quiet signal unchanged",
              max_diff);
    }

    ok = load_text("limiter_lookahead_ms=6\n", &cfg);
    check(ok && cfg.limiter_lookahead_ms == 6.0, "parser reads the limiter lookahead", 0);
    ok = load_text("limiter_lookahead_ms=99\n", &cfg);
    check(ok && cfg.limiter_lookahead_ms == kLimiterLookaheadMax, "parser clamps the limiter lookahead", 0);
    ok = load_text("limiter_enabled=1\n", &cfg);
    check(ok && cfg.limiter_lookahead_ms == 3.0, "lookahead defaults to 3 ms", 0);

    AppVersion current{ 1, 2, 12 };
    check(version_is_newer("1.2.13", current), "update check detects newer patch", 0);
    check(!version_is_newer("1.2.12", current), "update check rejects same version", 0);
    check(!version_is_newer("1.2.11", current), "update check rejects older version", 0);
    check(version_is_newer("v2.0.0", current), "update check accepts v prefix", 0);
    check(!version_is_newer("not-a-version", current), "update check rejects invalid version", 0);
    std::string ver, url;
    bool release_ok = parse_latest_release(
        "{\"tag_name\": \"v1.2.13\", \"html_url\": "
        "\"https://github.com/LightSuite/LightAPO/releases/tag/v1.2.13\"}",
        &ver, &url);
    check(release_ok && ver == "1.2.13" && url.find("/releases/tag/v1.2.13") != std::string::npos,
          "release JSON parsed", 0);
    check(!parse_latest_release(
              "{\"tag_name\":\"v1.2.13\",\"html_url\":\"https://evil.example/x\"}", &ver, &url),
          "release URL validated", 0);
    check(!parse_latest_release("{\"tag_name\":\"v1.2.13\"}", &ver, &url),
          "missing release URL rejected", 0);

    std::string cleaned;
    const char* err = nullptr;
    bool name_ok = valid_preset_name("  Rock  ", &cleaned, &err);
    check(name_ok && cleaned == "Rock", "preset name trims whitespace", 0);
    check(!valid_preset_name("   ", &cleaned, &err), "preset name rejects empty", 0);
    check(!valid_preset_name(std::string(65, 'a'), &cleaned, &err), "preset name rejects long names", 0);
    check(!valid_preset_name("bad/name", &cleaned, &err), "preset name rejects separators", 0);
    check(!valid_preset_name("name.", &cleaned, &err), "preset name rejects trailing dot", 0);
    check(!valid_preset_name("..", &cleaned, &err), "preset name rejects dot-dot", 0);
    check(history_date_key("C:\\x\\20261222-101010.txt") == "20261222",
          "history date key from timestamp file", 0);
    check(history_label("GPRO", "20261222", 2, 3) == "GPRO - 2026-12-22 *2",
          "history label with duplicate suffix", 0);
    check(history_label("GPRO", "20261222", 1, 1) == "GPRO - 2026-12-22",
          "history label single entry", 0);

    std::wstring ep_path =
        lighteq_flat_path_for_endpoint(L"{19FA7E5E-575C-4D03-B8B2-5AB94650F157}");
    check(ep_path.find(L"flat-19FA7E5E-575C-4D03-B8B2-5AB94650F157.bin") != std::wstring::npos,
          "endpoint flat path uses sanitized GUID", 0);
    check(lighteq_flat_path_for_endpoint(nullptr) == std::wstring(lighteq_flat_path()),
          "endpoint flat path falls back to legacy", 0);
}

static std::vector<float> run_limiter(double release_ms, const std::vector<float>& in)
{
    LightEqConfig cfg = default_lighteq_config();
    cfg.limiter_enabled = true;
    cfg.limiter_ceiling_db = -1.0;
    cfg.limiter_release_ms = release_ms;
    EqEngine eng;
    std::vector<float> out(in.size());
    if (eng.init(cfg, 48000, 2))
        eng.process(out.data(), in.data(), (unsigned)(in.size() / 2));
    return out;
}

static double peak_db(const std::vector<float>& v)
{
    double p = 1e-9;
    for (float x : v)
        p = std::fmax(p, std::fabs(x));
    return 20.0 * std::log10(p);
}

static void run_config_size_checks()
{
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, dir);
    GetTempFileNameW(dir, L"leq", 0, path);
    LightEqConfig cfg;
    for (int huge = 0; huge < 2; huge++) {
        FILE* f = nullptr;
        if (_wfopen_s(&f, path, L"wb") != 0 || !f)
            break;
        fputs("enabled=1\ngraphic_eq=100:1", f);
        for (int i = 0; i < (huge ? 60000 : 1000); i++)
            fputs(",1000:1", f);
        fclose(f);
        bool loaded = load_lighteq_config(path, &cfg);
        check(loaded == !huge, huge ? "an oversized config file is rejected"
                                    : "a config file with many bands still loads", 0);
    }
    DeleteFileW(path);
}

static void run_limiter_checks()
{
    const int sr = 48000;
    for (double release : { 0.0, 50.0, 400.0 }) {
        // A second peak arrives while the gain is held for the first one.
        std::vector<float> v(sr * 2, 0.0f);
        v[sr] = v[sr + 1] = 2.0f;
        v[sr + 192] = v[sr + 193] = 1.99f;
        double p = peak_db(run_limiter(release, v));
        check(p > -1.1 && p <= -0.9999, "limiter holds the ceiling for close peaks, dBFS", p);

        unsigned s = 1;
        for (float& x : v) {
            s = s * 1664525u + 1013904223u;
            x = (float)(((s >> 8) % 2000 / 1000.0 - 1.0) * ((s >> 20) % 50 == 0 ? 8.0 : 0.7));
        }
        p = peak_db(run_limiter(release, v));
        check(p > -1.1 && p <= -0.9999, "limiter holds the ceiling for noise, dBFS", p);
    }
    for (double hz : { 40.0, 100.0, 1000.0 }) {
        std::vector<float> v(sr * 2 * 4);
        for (size_t i = 0; i < v.size(); i++)
            v[i] = (float)(2.0 * std::sin(kTwoPi * hz * (double)(i / 2) / sr));
        std::vector<float> o = run_limiter(0.0, v);
        double a = 0.0, b = 0.0, rest = 0.0;
        for (int i = 0; i < sr; i++) {
            a += o[2 * (sr * 3 + i)] * std::sin(kTwoPi * hz * i / sr) * 2.0 / sr;
            b += o[2 * (sr * 3 + i)] * std::cos(kTwoPi * hz * i / sr) * 2.0 / sr;
        }
        for (int i = 0; i < sr; i++) {
            double e = o[2 * (sr * 3 + i)] - a * std::sin(kTwoPi * hz * i / sr)
                       - b * std::cos(kTwoPi * hz * i / sr);
            rest += e * e;
        }
        double d = 100.0 * std::sqrt(rest / sr) / std::sqrt((a * a + b * b) / 2.0);
        check(d < 0.01, "limiter distortion on a sustained tone, percent", d);
    }
    {
        // The right channel is constant, so it shows the shared gain directly.
        std::vector<float> v(sr * 2 * 5);
        for (size_t i = 0; i < v.size() / 2; i++) {
            v[2 * i] = i > sr && i < sr * 1.05 ? 3.0f : 0.0f;
            v[2 * i + 1] = 0.5f;
        }
        std::vector<float> o = run_limiter(0.0, v);
        double jump = 0.0;
        for (size_t i = sr / 2; i + 1 < o.size() / 2; i++)
            jump = std::fmax(jump, std::fabs(20.0 * std::log10(o[2 * i + 3] / o[2 * i + 1])));
        check(jump < 0.4, "limiter gain moves gradually, dB per sample", jump);
        check(o.back() > 0.497f, "limiter gain recovers after the peak", o.back());
    }
    {
        // Loud hits of 120 ms at 120 BPM: automatic release must not stay pressed down.
        const int beat = sr / 2;
        std::vector<float> v(beat * 2 * 16);
        for (int i = 0; i < beat * 16; i++) {
            const double t = (double)(i % beat) / sr;
            v[2 * i] = t < 0.12 ? (float)(3.5 * std::sin(kTwoPi * 60.0 * t) * (1.0 - t / 0.12)) : 0.0f;
            v[2 * i + 1] = 0.1f;
        }
        std::vector<float> o = run_limiter(0.0, v);
        const double db = 20.0 * std::log10(o[2 * (beat * 15 + sr / 5) + 1] / 0.1);
        check(db > -1.0, "automatic release recovers between beats, dB", db);
    }
}

static void run_mixer_checks()
{
    float l = 0.0f, r = 0.0f;
    pan_to_gains(0.0f, &l, &r);
    check(l == 1.0f && r == 1.0f, "centered pan keeps both sides", 0.0);
    pan_to_gains(-1.0f, &l, &r);
    check(l == 1.0f && r == 0.0f, "full left pan silences the right", r);
    bool same = true;
    for (float p : { -1.0f, -0.4f, 0.0f, 0.25f, 1.0f }) {
        pan_to_gains(p, &l, &r);
        same = same && std::fabs(gains_to_pan(l, r) - p) < 1e-5f;
    }
    check(same, "pan survives a round trip", 0.0);
    check(std::fabs(volume_to_fader(fader_to_volume(0.37f)) - 0.37f) < 1e-5f,
          "fader survives a round trip", 0.0);

    const SoloState::Keys all = { L"a", L"b", L"c" };
    SoloState s;
    s.observe(L"a", false);
    s.observe(L"b", false);
    s.observe(L"c", true); // muted by the user
    s.click(L"a", false);
    s.update_held(all);
    check(!s.should_mute(L"a") && s.should_mute(L"b") && s.should_mute(L"c"), "solo mutes the rest", 0.0);
    check(s.held() == SoloState::Keys({ L"b" }), "only solo mutes are held", 0.0);
    s.click(L"b", true);
    s.update_held(all);
    check(!s.should_mute(L"a") && !s.should_mute(L"b") && s.held().empty(), "ctrl+click adds to the solo", 0.0);
    s.click(L"b", false);
    check(s.should_mute(L"a") && !s.should_mute(L"b"), "plain click solos only one", 0.0);
    s.click(L"b", false);
    s.update_held(all);
    check(!s.any_solo() && !s.should_mute(L"a") && s.should_mute(L"c"), "clearing keeps the user's mute", 0.0);

    // "b" closes while silenced by a solo and opens again later.
    s.click(L"a", false);
    s.update_held(all);
    s.keep_only({ L"a" });
    s.clear();
    s.update_held({ L"a" });
    check(s.held().count(L"b") == 1, "a closed app stays listed to be unmuted", 0.0);
    s.observe(L"b", true); // Windows remembered the mute
    s.update_held({ L"a", L"b" });
    check(!s.should_mute(L"b") && s.held().count(L"b") == 0, "and is unmuted when it returns", 0.0);

    // LightAPO closed unexpectedly during a solo.
    SoloState next;
    next.set_held({ L"b" });
    next.observe(L"b", true);
    next.observe(L"c", true);
    check(!next.should_mute(L"b") && next.should_mute(L"c"), "restart undoes solo mutes only", 0.0);

    s = SoloState();
    s.observe(L"a", false);
    s.observe(L"b", false);
    s.click(L"a", false);
    s.keep_only({ L"b" });
    check(!s.should_mute(L"b"), "closing the soloed app ends the solo", 0.0);
}

static void run_presets_checks()
{
    std::vector<std::string> paths = {
        "C:\\h\\Rock\\20261222-111111.txt", "C:\\h\\Rock\\20261222-101010-2.txt", "C:\\h\\Rock\\old copy.txt"
    };
    const std::vector<PresetHistoryEntry> hist = build_preset_history(paths);
    check(hist.size() == 3 && hist[0].label == "22 Dec 2026, 11:11" && hist[1].label == "22 Dec 2026, 10:10" &&
              hist[2].label == "old copy.txt" && hist[1].path == paths[1],
          "earlier versions say their date and time", (double)hist.size());
    std::vector<std::string> many(25);
    for (int i = 0; i < 25; i++)
        many[(size_t)i] = "C:\\h\\Rock\\20261222-1010" + std::to_string(i) + ".txt";
    check(build_preset_history(many).size() == 20, "preset history caps at 20 entries", 0.0);

    std::vector<std::string> profiles = { "rock", "Default", "Ambient", "bass" };
    sort_profile_names(profiles);
    check(profiles.size() == 4 && profiles[0] == "Default" && profiles[1] == "Ambient" &&
          profiles[2] == "bass" && profiles[3] == "rock",
          "profile names sort case-insensitively with Default first", 0.0);
    profiles = { "zeta", "Alpha" };
    sort_profile_names(profiles);
    check(profiles.size() == 3 && profiles[0] == "Default" && profiles[1] == "Alpha" &&
          profiles[2] == "zeta", "missing Default profile is inserted first", 0.0);

    std::vector<std::string> sectioned = { "Rock", "GPRO", "Default", "Alpha", "Jazz" };
    std::vector<char> user_flags = { 0, 1, 0, 1, 0 };
    sort_profile_names_sectioned(sectioned, user_flags);
    check(sectioned == std::vector<std::string>{ "Alpha", "GPRO", "Default", "Jazz", "Rock" } &&
          user_flags == std::vector<char>{ 1, 1, 0, 0, 0 },
          "sectioned profile sort groups user presets before defaults", 0.0);
    std::vector<PresetListRow> rows = build_preset_rows(sectioned, user_flags);
    check(rows.size() == 7 && rows[0].header && rows[0].label == "Your presets" &&
          !rows[1].header && rows[1].label == "Alpha" && rows[1].profile_index == 0 &&
          rows[2].label == "GPRO" && rows[2].profile_index == 1 &&
          rows[3].header && rows[3].label == "Included" &&
          rows[4].label == "Default" && rows[4].profile_index == 2 &&
          rows[5].label == "Jazz" && rows[6].label == "Rock",
          "the list of presets names its two parts", 0.0);
    check(build_preset_rows({ "Default" }, { 0 }).size() == 2, "a part without presets has no name", 0.0);

    std::vector<std::wstring> names = {
        L"20261221-090000.txt", L"20261222-101010.txt", L"20261222-111111.txt"
    };
    sort_history_file_names(names);
    check(names[0] == L"20261222-111111.txt" && names[1] == L"20261222-101010.txt" &&
          names[2] == L"20261221-090000.txt", "history files sort newest first", 0.0);

    std::wstring path;
    check(!profile_file_path(L"C:\\data\\profiles", L"", &path) &&
          profile_file_path(L"C:\\data\\profiles", L"Rock", &path) &&
          path == L"C:\\data\\profiles\\Rock.txt" &&
          profile_file_path(L"C:\\data\\profiles", L"\u00dc", &path) &&
          path == L"C:\\data\\profiles\\\u00dc.txt",
          "profile path resolves name to profiles folder", 0.0);
    check(history_snapshot_file_name(L"C:\\data\\history\\Rock", 2026, 12, 22, 10, 10, 10, 0) ==
              L"C:\\data\\history\\Rock\\20261222-101010.txt" &&
          history_snapshot_file_name(L"C:\\data\\history\\Rock", 2026, 12, 22, 10, 10, 10, 2) ==
              L"C:\\data\\history\\Rock\\20261222-101010-2.txt",
          "history snapshot names carry timestamp and collision suffix", 0.0);
}

static void run_diagnostics_checks()
{
    const std::string profile = "C:\\Users\\Example";
    check(hide_user_folders("C:\\Users\\Example\\a and c:/users/EXAMPLE/b", profile) == "%USERPROFILE%\\a and %USERPROFILE%/b",
          "the folder of the user is hidden, however it is written", 0.0);
    check(hide_user_folders("D:\\Users\\Somebody else\\x\nC:\\Users\\EXAMPL~1\\y", profile) == "%USERPROFILE%\\x\n%USERPROFILE%\\y",
          "the folder of any other user too", 0.0);
    check(hide_user_folders("C:\\Other\\file", profile) == "C:\\Other\\file" && hide_user_folders("C:\\Other", "") == "C:\\Other",
          "other paths stay", 0.0);

    check(trim_log_tail("line1\nline2\nline3\n", false, 40) == "line1\nline2\nline3", "log tail trims trailing newlines", 0.0);
    check(trim_log_tail("a\nbbbb\ncccc\n", true, 40) == "bbbb\ncccc", "log tail drops the partial first line", 0.0);
    check(trim_log_tail("l1\nl2\nl3\nl4\nl5\n", false, 2) == "l4\nl5", "log tail keeps the last requested lines", 0.0);
    check(trim_log_tail("\n\r\n", false, 5) == "(empty)", "log tail reports empty content", 0.0);

    const std::string row = "**********************\r\n", header = row + "Machine: SECRET\r\n" + row;
    check(installer_lines(header + "Installed.\r\n" + row + "End\r\n" + row) == "Installed.\r\n" &&
              installer_lines(header + "Stopped here\r\n") == "Stopped here\r\n" &&
              installer_lines("Installed.\r\n" + row + "End\r\n" + row) == "Installed.\r\n",
          "the installation log leaves out what PowerShell adds", 0.0);
    check(installer_lines(row + "Machine: SECRET\r\n").empty() && installer_lines(header).find("SECRET") == std::string::npos &&
              installer_lines("Plain text") == "Plain text", "the name of the computer never gets in the report", 0.0);

    DiagnosticsSnapshot s;
    s.os = "Windows 11 Pro 25H2, build 26200.1";
    s.language = "en-US";
    s.ui_scale = 1.25;
    s.theme = "Dark";
    s.output = "Speakers (Example Audio)";
    s.output_rate = 48000;
    s.output_bits = 24;
    s.output_channels = 2;
    s.effect_registered = s.effect_file = s.effect_working = s.effect_on_output = true;
    s.outputs = 3;
    s.outputs_with_effect = 2;
    s.cards = { "Example Audio", "Headset (USB)" };
    s.eq_mode = "Advanced";
    s.band_count = 2;
    s.preamp_db = -2.5;
    s.bass_db = 3.0;
    s.bass_hz = 80.0;
    s.limiter_enabled = true;
    s.recorder_source = "PC audio";
    s.log_tail = "saved C:\\Users\\Example\\Music\\a.mp3\r\n```";
    s.install_tail = "INSTALL LINE";
    s.user_profile = profile;
    const std::string report = build_report(s, "No sound since yesterday", true);
    check(report ==
              "### What happened\nNo sound since yesterday\n\n### System\n"
              "- LightAPO " LIGHTAPO_VERSION_ANSI "\n"
              "- Windows 11 Pro 25H2, build 26200.1\n"
              "- Screen 125 %, theme Dark, language en-US\n"
              "- Output: Speakers (Example Audio), 48 kHz, 24-bit, 2 channels\n"
              "- Audio effect: installed and working, on 2 of 3 outputs\n"
              "- Sound cards: Example Audio; Headset (USB)\n"
              "- Equalizer: on, Advanced, 2 bands, preamp -2.5 dB, bass 3.0 dB at 80 Hz, auto clip off\n"
              "- Limiter: on, ceiling -1.0 dB, release auto\n"
              "- Recorder: PC audio\n"
              "\n### Log\n```\nsaved %USERPROFILE%\\Music\\a.mp3\n'''\n```\n"
              "\n### Installation log\n```\nINSTALL LINE\n```\n",
          "the report is a GitHub issue", 0.0);
    const std::string brief = build_report(s, "", false);
    check(brief.find("(describe it here)") != std::string::npos && brief.find("### Log") == std::string::npos &&
              brief.find("INSTALL LINE") == std::string::npos, "without the log, nothing of it is there", 0.0);

    bool copied = true;
    const std::string link = mail_link("a@example.com", "LightAPO report", "a b\n& \xC3\xB1", &copied);
    check(link == "mailto:a@example.com?subject=LightAPO%20report&body=a%20b%0D%0A%26%20%C3%B1" && !copied, "a short report goes in the mail", 0.0);
    const std::string cut = mail_link("a@example.com", "s", std::string(5000, 'x'), &copied);
    check(copied && cut.size() < 200 && cut.find("clipboard") != std::string::npos, "a long report is pasted by the user", (double)cut.size());
}

static void run_tray_checks()
{
    check(tray_icon_state(true, false) == 0, "tray icon state: EQ on", 0.0);
    check(tray_icon_state(false, false) == 1, "tray icon state: EQ off", 0.0);
    check(tray_icon_state(true, true) == 2, "tray icon state: recording", 0.0);
    check(tray_icon_state(false, true) == 3, "tray icon state: recording EQ off", 0.0);

    check(strcmp(tray_tip_for_state(0), "LightAPO") == 0 &&
          strcmp(tray_tip_for_state(1), "LightAPO - EQ off") == 0 &&
          strcmp(tray_tip_for_state(2), "LightAPO - Recording") == 0 &&
          strcmp(tray_tip_for_state(3), "LightAPO - Recording (EQ off)") == 0,
          "tray tooltips match each state", 0.0);

    check(tray_icon_slot_for_state(0) == 0 && tray_icon_slot_for_state(3) == 3 &&
          tray_icon_slot_for_state(-1) == -1 && tray_icon_slot_for_state(4) == -1,
          "tray icon uses variant slots only for valid states", 0.0);
    check(tray_icon_variant_bypass(1) && !tray_icon_variant_bypass(2) &&
          tray_icon_variant_recording(2) && !tray_icon_variant_recording(1) &&
          tray_icon_variant_bypass(3) && tray_icon_variant_recording(3),
          "tray icon variant flags match state bits", 0.0);

    TrayMenuFlags flags = {};
    flags.eq_enabled = true;
    flags.auto_clip = false;
    flags.recording = false;
    flags.paused = false;
    flags.auto_level = true;
    flags.rec_source = 1;
    TrayMenuItemState item = tray_menu_item_state(TRAY_CMD_ENABLED, flags, 0);
    check(strcmp(item.label, "EQ Enabled") == 0 && item.checked && item.enabled,
          "tray menu EQ item reflects state", 0.0);
    item = tray_menu_item_state(TRAY_CMD_AUTOCLIP, flags, 0);
    check(strcmp(item.label, "Auto clip") == 0 && !item.checked && item.enabled,
          "tray menu auto clip item reflects state", 0.0);
    item = tray_menu_item_state(TRAY_CMD_RECORD, flags, 0);
    check(strcmp(item.label, "Record") == 0 && item.enabled,
          "tray menu record item idle", 0.0);
    item = tray_menu_item_state(TRAY_CMD_PAUSE, flags, 0);
    check(strcmp(item.label, "Pause") == 0 && !item.enabled,
          "tray menu pause disabled while idle", 0.0);
    item = tray_menu_item_state(TRAY_CMD_SOURCE, flags, 1);
    check(strcmp(item.label, "PC audio") == 0 && item.checked && item.enabled,
          "tray menu source item enabled when idle", 0.0);

    flags.recording = true;
    flags.paused = true;
    flags.auto_level = false;
    item = tray_menu_item_state(TRAY_CMD_RECORD, flags, 0);
    check(strcmp(item.label, "Stop") == 0, "tray menu record item while recording", 0.0);
    item = tray_menu_item_state(TRAY_CMD_PAUSE, flags, 0);
    check(strcmp(item.label, "Resume") == 0 && item.enabled,
          "tray menu pause item while paused", 0.0);
    item = tray_menu_item_state(TRAY_CMD_AUTOLEVEL, flags, 0);
    check(!item.checked, "tray menu auto-level checkbox", 0.0);
    item = tray_menu_item_state(TRAY_CMD_SOURCE, flags, 1);
    check(item.checked && !item.enabled,
          "tray menu source item disabled while recording", 0.0);
    item = tray_menu_item_state(TRAY_CMD_SOURCE, flags, 0);
    check(strcmp(item.label, "Microphone") == 0 && !item.checked,
          "tray menu source label and check", 0.0);

    flags.limiter_enabled = true;
    flags.limiter_ceiling_db = -6.0;
    flags.limiter_release_ms = 100.0;
    item = tray_menu_item_state(TRAY_CMD_LIMITER_TOGGLE, flags, 0);
    check(item.checked && strcmp(item.label, "Enabled") == 0,
          "tray limiter toggle checked", 0.0);
    item = tray_menu_item_state(TRAY_CMD_LIMITER_CEILING, flags, -6 + 12);
    check(item.checked && strcmp(item.label, "-6 dB") == 0,
          "tray limiter ceiling checked", 0.0);
    item = tray_menu_item_state(TRAY_CMD_LIMITER_CEILING, flags, 0);
    check(!item.checked && strcmp(item.label, "-12 dB") == 0,
          "tray limiter ceiling label", 0.0);
    item = tray_menu_item_state(TRAY_CMD_LIMITER_RELEASE, flags, 2);
    check(item.checked && strcmp(item.label, "100 ms") == 0,
          "tray limiter release checked", 0.0);
    item = tray_menu_item_state(TRAY_CMD_LIMITER_RELEASE, flags, 0);
    check(!item.checked && strcmp(item.label, "Auto") == 0,
          "tray limiter release auto label", 0.0);

    TrayCommand cmd = tray_decode_command(TRAY_ID_ENABLED, 0);
    check(cmd.action == TRAY_CMD_ENABLED, "tray command maps EQ toggle", 0.0);
    cmd = tray_decode_command(TRAY_ID_SOURCE_BASE + 2, 0);
    check(cmd.action == TRAY_CMD_SOURCE && cmd.value == 2,
          "tray command maps source index", 0.0);
    cmd = tray_decode_command(LIMITER_ID_CEILING_BASE + 9, 0);
    check(cmd.action == TRAY_CMD_LIMITER_CEILING && cmd.value == -3,
          "tray command maps limiter ceiling", 0.0);
    cmd = tray_decode_command(LIMITER_ID_RELEASE_BASE + 4, 0);
    check(cmd.action == TRAY_CMD_LIMITER_RELEASE && cmd.value == 4 &&
          tray_limiter_release_ms(cmd.value) == 400.0,
          "tray command maps limiter release", 0.0);
    cmd = tray_decode_command(PROFILE_ID_BASE + 1, 2);
    check(cmd.action == TRAY_CMD_PROFILE && cmd.value == 1,
          "tray command maps preset profile", 0.0);
    cmd = tray_decode_command(PROFILE_ID_BASE + 2, 2);
    check(cmd.action == TRAY_CMD_NONE, "tray command rejects profile out of range", 0.0);
    cmd = tray_decode_command(999, 0);
    check(cmd.action == TRAY_CMD_NONE, "tray command rejects unknown id", 0.0);
    check(strcmp(tray_menu_item_state(TRAY_CMD_SHOW, flags, 0).label, "Open LightAPO") == 0 &&
          strcmp(tray_menu_item_state(TRAY_CMD_MIXER, flags, 0).label, "Mixer") == 0 &&
          strcmp(tray_menu_item_state(TRAY_CMD_SETTINGS, flags, 0).label, "Settings") == 0 &&
          strcmp(tray_menu_item_state(TRAY_CMD_QUIT, flags, 0).label, "Quit") == 0,
          "tray menu static labels", 0.0);

    char summary[128] = "";
    tray_status_summary(true, "Rock", summary, sizeof(summary));
    check(strcmp(summary, "EQ: On\nPreset: Rock") == 0,
          "tray status summary shows EQ state and active preset", 0.0);
    tray_status_summary(false, "", summary, sizeof(summary));
    check(strcmp(summary, "EQ: Off\nPreset: Default") == 0,
          "tray status summary falls back to Default preset", 0.0);
}

static void run_window_fit_checks()
{
    for (float dpi : { 1.0f, 1.25f, 1.5f, 1.75f, 2.0f }) {
        const int w = (int)std::lround(kBaseW * dpi), h = (int)std::lround(kBaseH * dpi);
        const PageFit normal = fit_page_to(w, h, dpi), wide = fit_page_to(w * 2, h, dpi), narrow = fit_page_to((int)(w * 0.8f), h, dpi);
        check(normal.scale == dpi && normal.w == kBaseW && normal.h == kBaseH, "the normal size is the one of the design", dpi);
        check(wide.scale == dpi && std::abs(wide.w - kBaseW * 2) <= 1 && wide.h == kBaseH, "a wider window has more room", wide.w);
        check(narrow.scale < dpi * 0.801f && narrow.w == kBaseW && std::lround(narrow.w * narrow.scale) <= w, "a narrow window makes all smaller", narrow.scale);
        check(narrow.h > kBaseH && std::lround(narrow.h * narrow.scale) <= h, "and uses the height that is left", narrow.h);
    }
}

static void run_list_checks()
{
    ListView v;
    v.count = 20;
    v.visible = 8;
    v.move_to(99);
    check(v.first == 12 && v.scrolls(), "a list stops at its last row", v.first);
    v.move_to(-3);
    check(v.first == 0, "and at its first row", v.first);
    v.reveal(7);
    check(v.first == 0, "a row on screen does not move the list", v.first);
    v.reveal(8);
    check(v.first == 1, "the next row moves it by one", v.first);
    v.reveal(0);
    check(v.first == 0, "and back", v.first);
    check(v.thumb(400) == 160 && v.thumb(40) == 28, "the scroll bar shows how much is on screen", v.thumb(400));
    v.count = 5;
    v.move_to(4);
    check(v.first == 0 && !v.scrolls() && v.thumb(400) == 400, "a short list does not move", v.first);
    v.count = 0;
    v.move_to(1);
    check(v.first == 0 && !v.scrolls(), "an empty list neither", v.first);

    std::vector<RecordingEntry> items(3);
    items[0].name = "old";
    items[0].mtime = 10;
    items[1].name = "new";
    items[1].mtime = 1ULL << 32;
    items[2].name = "mid";
    items[2].mtime = 20;
    sort_recordings(items);
    check(items[0].name == "new" && items[1].name == "mid" && items[2].name == "old", "recordings go from new to old", 0.0);
}

static void run_flat_fallback_checks()
{
    FlatFallback f;
    f.start(1000);
    check(!f.should_open(2500) && f.should_open(2501),
          "flat fallback listens to the loopback after a stall", 0.0);

    // Nothing playing: the loopback has no audio, for any length of time.
    for (unsigned long long t = 2501; t < 60000; t += 10)
        f.loopback_heard(t, 0.0f);
    check(!f.use_loopback, "flat fallback keeps the tap during silence", 0.0);

    // Playback resumes: the loopback may be heard just before the tap advances.
    f.loopback_heard(60000, 0.5f);
    f.loopback_heard(60010, 0.5f);
    f.flat_advanced(60020);
    check(!f.use_loopback && !f.should_open(61520),
          "flat fallback keeps the tap when playback resumes", 0.0);
    f.loopback_heard(62000, 0.5f);
    check(!f.use_loopback, "flat fallback forgets audio heard before the tap advanced", 0.0);

    // Broken tap: the output is audible continuously and the tap does not move.
    for (unsigned long long t = 62020; t < 62500; t += 10)
        f.loopback_heard(t, 0.5f);
    check(!f.use_loopback, "flat fallback waits before leaving the tap", 0.0);
    f.loopback_heard(62500, 0.5f);
    check(f.use_loopback, "flat fallback uses the loopback when the tap is broken", 0.0);
    f.loopback_heard(62510, 0.0f);
    check(f.use_loopback, "flat fallback stays on the loopback in quiet parts", 0.0);
    f.flat_advanced(70000);
    check(!f.use_loopback, "flat fallback returns to the tap when it recovers", 0.0);

    // A brief audible blip followed by silence must not count as continuous audio.
    f.loopback_heard(71000, 0.5f);
    f.loopback_heard(71200, 0.0f);
    f.loopback_heard(72000, 0.5f);
    check(!f.use_loopback, "flat fallback restarts confirmation after silence", 0.0);
    for (unsigned long long t = 72010; t <= 72500; t += 10)
        f.loopback_heard(t, 0.5f);
    check(f.use_loopback, "flat fallback needs continuous audio before switching", 0.0);

    f.open_failed(80000);
    check(!f.should_open(81500) && f.should_open(81501),
          "flat fallback retries after the loopback fails", 0.0);
}

static void run_row_hit_checks()
{
    check(row_index_at(159, 160, 56, 8) == -1, "a point just above a list is not its first row", 0);
    check(row_index_at(105, 160, 56, 8) == -1, "a point one row above a list is outside", 0);
    check(row_index_at(160, 160, 56, 8) == 0, "the first pixel of a list is the first row", 0);
    check(row_index_at(607, 160, 56, 8) == 7, "the last pixel of a list is the last row", 0);
    check(row_index_at(608, 160, 56, 8) == -1, "a point below a list is outside", 0);
}

static AccControl acc_test_control(int id, AccRole role, bool enabled, int group)
{
    AccControl c;
    c.id = id;
    c.role = role;
    c.enabled = enabled;
    c.group = group;
    return c;
}

static void run_accessibility_checks()
{
    const std::vector<AccControl> page = {
        acc_test_control(1, AccRole::Text, true, 0),
        acc_test_control(2, AccRole::Button, true, 0),
        acc_test_control(3, AccRole::Button, false, 0),
        acc_test_control(10, AccRole::Slider, true, 1),
        acc_test_control(11, AccRole::Slider, true, 1),
        acc_test_control(12, AccRole::Slider, true, 1),
        acc_test_control(4, AccRole::Toggle, true, 0)
    };
    check(acc_next_stop(page, 0, 1) == 2, "Tab starts at the first usable control", 0);
    check(acc_next_stop(page, 0, -1) == 4, "Shift+Tab starts at the last control", 0);
    check(acc_next_stop(page, 2, 1) == 10, "Tab skips text and disabled controls", 0);
    check(acc_next_stop(page, 11, 1) == 4, "Tab leaves a group from any of its controls", 0);
    check(acc_next_stop(page, 11, -1) == 2, "Shift+Tab leaves a group backwards", 0);
    check(acc_next_stop(page, 4, 1) == 2, "Tab wraps around at the end", 0);
    check(acc_next_stop({}, 0, 1) == 0, "an empty page has no Tab stop", 0);
    check(acc_next_in_group(page, 10, 1) == 11, "Right moves to the next band", 0);
    check(acc_next_in_group(page, 11, -1) == 10, "Left moves to the previous band", 0);
    check(acc_next_in_group(page, 12, 1) == 12, "Right stays on the last band", 0);
    check(acc_next_in_group(page, 10, -1) == 10, "Left stays on the first band", 0);
    check(acc_next_in_group(page, 2, 1) == 2, "a control without group does not move", 0);
}

// Lowest contrast of a theme divided by its required minimum: 1 or more is readable.
static double theme_contrast_margin(const Theme& t)
{
    double worst = 100.0;
    auto need = [&worst](double minimum, COLORREF ink, std::initializer_list<COLORREF> surfaces) {
        for (COLORREF s : surfaces)
            worst = (std::min)(worst, contrast_ratio(ink, s) / minimum);
    };
    need(4.5, t.text, { t.bg, t.card, t.card2, t.control, t.control2, t.control_hover, t.control_pressed });
    need(4.5, t.text2, { t.bg, t.card, t.card2, t.control, t.control2 });
    need(4.5, t.accent, { t.card, t.card2 }); // text in the accent color goes only on cards
    need(3.0, t.accent, { t.control, t.control2 });
    need(4.5, t.disp_text, { t.disp, t.disp2 });
    need(4.5, t.disp_text2, { t.disp, t.disp2 });
    need(4.5, t.on_fill, { t.fill });
    need(4.5, t.on_accent, { t.accent });
    need(4.5, t.on_green, { t.green });
    need(4.5, t.on_rec, { t.rec });
    need(4.5, t.title_text, { t.title });
    need(3.0, t.mark, { t.bg, t.card, t.card2, t.control, t.control2 });
    need(3.0, t.curve, { t.disp, t.disp2 });
    need(3.0, t.green, { t.disp, t.disp2 });
    need(3.0, t.yellow, { t.disp, t.disp2 });
    need(3.0, t.red, { t.disp, t.disp2 });
    need(3.0, t.rec, { t.card, t.card2, t.control, t.control2 });
    return worst;
}

static void run_theme_checks()
{
    double worst = 100.0;
    for (int theme = 0; theme < THEME_COUNT; theme++)
        for (int tone = 0; tone < TONE_COUNT; tone++)
            for (int accent = 0; accent < ACCENT_COUNT; accent++) {
                ThemeChoice c;
                c.theme = theme;
                c.tone = tone;
                c.accent = accent;
                const double margin = theme_contrast_margin(make_theme(c));
                if (margin < 1.0)
                    printf("     %s, %s, %s: %.3f\n", kThemeNames[theme], kToneNames[tone], kAccentNames[accent], margin);
                worst = (std::min)(worst, margin);
            }
    check(worst >= 1.0, "every theme can be read", worst);

    worst = 100.0;
    for (int theme = THEME_DARK; theme <= THEME_LIGHT; theme++)
        for (int tone = 0; tone < TONE_COUNT; tone++)
            for (int i = 0; i < 27; i++) {
                ThemeChoice c;
                c.theme = theme;
                c.tone = tone;
                c.use_windows_accent = true;
                c.windows_accent = RGB(i % 3 * 127, i / 3 % 3 * 127, i / 9 * 127);
                worst = (std::min)(worst, theme_contrast_margin(make_theme(c)));
            }
    check(worst >= 1.0, "any Windows accent can be read", worst);

    ThemeChoice broken;
    broken.theme = 99;
    broken.tone = -4;
    broken.accent = 1000;
    check(make_theme(broken).bg == make_theme(ThemeChoice()).bg &&
              make_theme(broken).accent == RGB(0xdb, 0x9e, 0xe5),
          "a damaged theme setting falls back to Dark and violet", 0);
}

static std::string read_text(const wchar_t* path)
{
    std::string text;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"rb") != 0 || !f)
        return text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    fclose(f);
    return text;
}

static bool write_text(const wchar_t* path, const std::string& text)
{
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"wb") != 0 || !f)
        return false;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    return ok;
}

static void run_mode_checks()
{
    const wchar_t* path = L"test_modes.txt";

    // Original: nothing new in the file, and an old file means Original.
    LightEqConfig cfg = default_lighteq_config();
    cfg.bands[10].gain = 4.5;
    save_lighteq_config(path, cfg);
    const std::string original = read_text(path);
    check(original.find("eq_mode") == std::string::npos && original.find("simple") == std::string::npos &&
              original.find("original_eq") == std::string::npos,
          "an Original preset is written as before", (double)original.size());
    LightEqConfig back;
    check(load_lighteq_config(path, &back) && back.mode == EQ_ORIGINAL && back.bands.size() == 31 &&
              back.bands[10].gain == 4.5 && back.curve.empty(),
          "an old preset opens in Original", (double)back.bands.size());

    // Every mode keeps its own bands in the same file.
    cfg.mode = EQ_ADVANCED;
    cfg.lowshelf_gain_db = 3.0;
    cfg.simple = eq_simple_defaults(4);
    cfg.simple[1].gain = -2.5;
    cfg.advanced = { { EqShape::LowCut, 35.0, 0.0, 0.71, true }, { EqShape::Bell, 1000.0, 6.0, 1.4, true },
                     { EqShape::Notch, 3000.0, 0.0, 4.0, true }, { EqShape::HighShelf, 9000.0, -4.0, 0.71, true },
                     { EqShape::Bell, 200.0, 12.0, 2.0, false } };
    LightEqConfig dragged = cfg;
    dragged.advanced[1].freq = 1234.56789012;
    dragged.advanced[1].gain = 3.14159265;
    dragged.preamp_db = -1.0 / 3.0;
    save_lighteq_config(path, dragged);
    check(load_lighteq_config(path, &back) && same_lighteq_settings(back, dragged), "settings are the same after saving them", 0);
    back.enabled = !back.enabled;
    check(same_lighteq_settings(back, dragged), "the switch does not count as a change", 0);
    back.advanced[4].on = !back.advanced[4].on;
    check(!same_lighteq_settings(back, dragged), "any other change is noticed", 0);

    save_lighteq_config(path, cfg);
    bool same = load_lighteq_config(path, &back) && back.mode == EQ_ADVANCED && back.advanced.size() == 5 &&
                back.simple.size() == 4 && back.simple[1].gain == -2.5 && back.bands[10].gain == 4.5 &&
                back.curve.size() == (size_t)kEqCurvePoints;
    for (size_t i = 0; same && i < 5; i++)
        same = back.advanced[i].shape == cfg.advanced[i].shape && back.advanced[i].freq == cfg.advanced[i].freq &&
               back.advanced[i].q == cfg.advanced[i].q && back.advanced[i].on == cfg.advanced[i].on;
    check(same, "a preset keeps the bands of the three modes", (double)back.advanced.size());
    check(read_text(path).size() < 16384, "a preset with 512 points stays small", (double)read_text(path).size());

    // What was asked for against what the engine really does.
    double worst = 0.0;
    for (double f : { 60.0, 100.0, 200.0, 500.0, 1000.0, 1600.0, 4000.0, 8000.0, 14000.0 })
        worst = (std::max)(worst, std::fabs(gain_db(back, f) - eq_response_db(cfg, f)));
    check(worst < 0.15, "Advanced sounds like its curve", worst);
    cfg.mode = EQ_SIMPLE;
    worst = 0.0;
    for (double f : { 40.0, 70.0, 200.0, 1200.0, 3000.0, 10000.0, 15000.0 })
        worst = (std::max)(worst, std::fabs(gain_db(cfg, f) - eq_response_db(cfg, f)));
    check(worst < 0.15, "Simple sounds like its curve", worst);
    cfg.mode = EQ_ORIGINAL;
    worst = 0.0;
    for (double f : { 40.0, 70.0, 200.0, 220.0, 1200.0, 3000.0, 15000.0 })
        worst = (std::max)(worst, std::fabs(gain_db(cfg, f) - eq_response_db(cfg, f)));
    check(worst < 0.15, "Original is drawn as it sounds", worst);

    // Known values of each shape.
    EqPoint p = { EqShape::Bell, 1000.0, 6.0, 1.0, true };
    check(std::fabs(eq_point_db(p, 1000.0) - 6.0) < 0.001 && std::fabs(eq_point_db(p, 20.0)) < 0.02, "bell", eq_point_db(p, 1000.0));
    p.shape = EqShape::LowShelf;
    check(std::fabs(eq_point_db(p, 20.0) - 6.0) < 0.05 && std::fabs(eq_point_db(p, 20000.0)) < 0.05, "low shelf", eq_point_db(p, 20.0));
    p.shape = EqShape::HighShelf;
    check(std::fabs(eq_point_db(p, 20000.0) - 6.0) < 0.05 && std::fabs(eq_point_db(p, 20.0)) < 0.05, "high shelf", eq_point_db(p, 20000.0));
    p.shape = EqShape::LowCut;
    p.q = 0.7071;
    check(std::fabs(eq_point_db(p, 1000.0) + 3.01) < 0.05 && std::fabs(eq_point_db(p, 500.0) + 12.3) < 0.5, "low cut", eq_point_db(p, 500.0));
    p.shape = EqShape::HighCut;
    check(std::fabs(eq_point_db(p, 1000.0) + 3.01) < 0.05 && eq_point_db(p, 4000.0) < -23.0, "high cut", eq_point_db(p, 4000.0));
    p.shape = EqShape::Notch;
    check(eq_point_db(p, 1000.0) < -80.0 && std::fabs(eq_point_db(p, 50.0)) < 0.1, "notch", eq_point_db(p, 1000.0));

    // Flat points keep the engine on its cheap path.
    LightEqConfig flat = default_lighteq_config();
    flat.mode = EQ_SIMPLE;
    flat.simple = eq_simple_defaults(8);
    bool zero = true;
    for (const EqBand& b : eq_played_bands(flat))
        zero = zero && b.gain == 0.0;
    check(zero, "flat points are exactly 0 dB", 0);

    // Damaged files.
    LightEqConfig d;
    write_text(path, "eq_mode=simple\nsimple_eq=bell:100:2:1:1,rubbish,bell:nan:9:1:1,bell:99999:99:0:1\ngraphic_eq=20:0,20000:0\n");
    check(load_lighteq_config(path, &d) && d.simple.size() == 3 && std::isfinite(d.simple[1].freq) &&
              d.simple[2].freq <= kEqFreqMax && d.simple[2].gain <= kBandMax && d.simple[2].q >= kEqQMin,
          "damaged points are skipped or limited", (double)d.simple.size());
    write_text(path, "eq_mode=simple\ngraphic_eq=20:0,20000:0\n");
    check(load_lighteq_config(path, &d) && d.simple.size() == 6, "Simple without points starts flat", (double)d.simple.size());
    write_text(path, "eq_mode=future\ngraphic_eq=20:1,20000:1\n");
    check(load_lighteq_config(path, &d) && d.mode == EQ_ORIGINAL && d.bands.size() == 2, "an unknown mode opens as Original", d.mode);
    std::string many = "eq_mode=advanced\ngraphic_eq=20:0\nadvanced_eq=";
    for (int i = 0; i < 100; i++)
        many += "bell:100:1:1:1,";
    write_text(path, many);
    check(load_lighteq_config(path, &d) && d.advanced.size() == (size_t)kEqAdvancedMax, "Advanced never goes over 24 bands", (double)d.advanced.size());
    _wremove(path);

    // Changing the number of bands in Simple.
    std::vector<EqPoint> v = eq_simple_defaults(6);
    eq_simple_resize(&v, 8);
    check(v.size() == 8 && v[0].freq == 160.0, "untouched points become the defaults of the new count", (double)v.size());
    v[2].gain = 5.0;
    v[5].gain = -1.0;
    check(eq_simple_loss(v, 4) == 0, "flat points can go without asking", eq_simple_loss(v, 4));
    eq_simple_resize(&v, 4);
    int kept = 0;
    for (const EqPoint& q : v)
        kept += q.gain != 0.0 ? 1 : 0;
    check(v.size() == 4 && kept == 2, "bands with changes stay", kept);
    for (EqPoint& q : v)
        q.gain = 2.0;
    eq_simple_resize(&v, 6);
    check(v.size() == 6 && v[0].freq < v[1].freq && v[4].freq < v[5].freq, "new points go in the gaps, in order", (double)v.size());
    for (EqPoint& q : v)
        q.gain = 2.0;
    check(eq_simple_loss(v, 4) == 2, "the app knows how many changes would be lost", eq_simple_loss(v, 4));
}

// Feeds a stereo sine with the given level for some seconds.
static void feed_sine(LoudnessMeter& m, double rate, double hz, double dbfs, double seconds, int channels = 2)
{
    const double amp = std::pow(10.0, dbfs / 20.0);
    const unsigned total = (unsigned)(rate * seconds);
    std::vector<float> block((size_t)480 * channels);
    for (unsigned pos = 0; pos < total; pos += 480) {
        for (unsigned i = 0; i < 480; i++)
            for (int c = 0; c < channels; c++)
                block[(size_t)i * channels + c] = c < 2 ? (float)(amp * std::sin(kTwoPi * hz * (pos + i) / rate)) : 0.0f;
        m.add(block.data(), 480);
    }
}

// Signals and expected values from EBU Tech 3341, tests 1 to 4.
static void run_loudness_checks()
{
    LoudnessMeter m;
    for (double rate : { 44100.0, 48000.0, 96000.0, 192000.0 }) {
        m.init(rate, 2);
        feed_sine(m, rate, 1000.0, -23.0, 20.0);
        check(std::fabs(m.integrated() + 23.0) < 0.1 && std::fabs(m.short_term() + 23.0) < 0.1,
              "a -23 dBFS tone reads -23 LUFS", m.integrated());
    }
    m.init(48000.0, 2);
    feed_sine(m, 48000.0, 1000.0, -33.0, 20.0);
    check(std::fabs(m.integrated() + 33.0) < 0.1, "a -33 dBFS tone reads -33 LUFS", m.integrated());
    m.init(48000.0, 2);
    feed_sine(m, 48000.0, 1000.0, -36.0, 10.0);
    feed_sine(m, 48000.0, 1000.0, -23.0, 60.0);
    feed_sine(m, 48000.0, 1000.0, -36.0, 10.0);
    check(std::fabs(m.integrated() + 23.0) < 0.1, "quiet parts are left out of the average", m.integrated());
    m.init(48000.0, 2);
    feed_sine(m, 48000.0, 1000.0, -72.0, 10.0);
    feed_sine(m, 48000.0, 1000.0, -36.0, 10.0);
    feed_sine(m, 48000.0, 1000.0, -23.0, 60.0);
    feed_sine(m, 48000.0, 1000.0, -36.0, 10.0);
    feed_sine(m, 48000.0, 1000.0, -72.0, 10.0);
    check(std::fabs(m.integrated() + 23.0) < 0.1, "near silence is left out too", m.integrated());
    m.reset();
    check(m.integrated() == LoudnessMeter::kSilence, "the average starts again after a reset", m.integrated());
    for (int i = 0; i < 400; i++)
        m.add(nullptr, 480);
    check(m.short_term() < -100.0f && m.integrated() == LoudnessMeter::kSilence, "silence has no loudness", m.short_term());
    m.init(48000.0, 6);
    feed_sine(m, 48000.0, 1000.0, -23.0, 5.0, 6);
    check(std::fabs(m.integrated() + 23.0) < 0.1, "5.1 outputs work", m.integrated());
    const float bad[4] = { NAN, INFINITY, 1.0f, -1.0f };
    m.init(48000.0, 2);
    m.add(bad, 2);
    feed_sine(m, 48000.0, 1000.0, -23.0, 5.0);
    check(std::isfinite(m.integrated()) && std::fabs(m.short_term() + 23.0) < 0.1, "broken samples do not stick", m.short_term());

    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    m.init(48000.0, 2);
    QueryPerformanceCounter(&a);
    feed_sine(m, 48000.0, 1000.0, -23.0, 60.0);
    QueryPerformanceCounter(&b);
    const double percent = (double)(b.QuadPart - a.QuadPart) / f.QuadPart / 60.0 * 100.0;
    check(percent < 1.0, "loudness uses under 1 % of one core, test tone included", percent);
}

static void run_spectrum_checks()
{
    const double pi = 3.14159265358979323846;
    for (double rate : { 44100.0, 48000.0, 96000.0, 192000.0 }) {
        const int n = SpectrumLevels::frames(rate);
        std::vector<float> sound(n * 2);
        for (double hz : { 50.0, 1000.0, 12000.0 }) {
            for (int i = 0; i < n; i++)
                sound[i * 2] = sound[i * 2 + 1] = (float)(0.1 * std::sin(2.0 * pi * hz * i / rate));
            SpectrumLevels s;
            s.update(sound.data(), rate, 0.03);
            const std::vector<float>& db = s.db();
            const int top = (int)(std::max_element(db.begin(), db.end()) - db.begin());
            const double found = SpectrumLevels::freq(top);
            check(std::fabs(std::log2(found / hz)) < 0.15, "the spectrum finds the frequency of a tone", found);
            check(std::fabs(db[top] + 20.0) < 1.6, "a tone at -20 dB reads -20 dB", db[top]);
            check(db[hz < 500.0 ? 200 : 20] < -75.0, "a tone does not spread to the other end", db[hz < 500.0 ? 200 : 20]);
        }
    }
    std::vector<float> sound(4096 * 2);
    for (int i = 0; i < 4096; i++)
        sound[i * 2] = (float)std::sin(2.0 * pi * 1000.0 * i / 48000.0); // left only
    SpectrumLevels s;
    s.update(sound.data(), 48000.0, 0.03);
    const float loud = *std::max_element(s.db().begin(), s.db().end());
    check(std::fabs(loud + 3.0) < 1.6, "one channel alone counts half of the power", loud);
    s.fall(0.1);
    check(std::fabs(*std::max_element(s.db().begin(), s.db().end()) - (loud - 6.0)) < 0.01, "it falls 60 dB per second", 0.0);
    s.fall(1.0);
    s.fall(1.0);
    check(s.empty(), "silence leaves nothing to draw", 0.0);
}

static Jack make_jack(unsigned widget, bool located, bool front, unsigned role, unsigned color = 0)
{
    Jack j;
    j.widget = widget;
    j.located = located;
    j.front = front;
    j.role = role;
    j.color = color;
    return j;
}

static void run_connector_checks()
{
    check(role_from_hda_device(0) == ROLE_SPEAKERS, "a line output is for speakers, not a line input", role_from_hda_device(0));
    check(role_from_hda_device(4) == ROLE_UNKNOWN, "a digital output is not a connector for speakers", role_from_hda_device(4));
    check(role_from_hda_device(10) == ROLE_MICROPHONE && role_from_hda_device(2) == ROLE_HEADPHONES && role_from_hda_device(8) == ROLE_LINE_IN,
          "the other uses match the standard", 0);
    check(hda_color(0x00FF00) == 4 && hda_color(0xFF80C0) == 9 && hda_color(0x0000FF) == 3 && hda_color(0) == 0, "colors of Windows", hda_color(0xFF80C0));

    // A board whose driver does not place its connectors, and what Windows says about it.
    std::vector<Jack> pins = { make_jack(0x14, false, false, ROLE_SPEAKERS), make_jack(0x18, false, false, ROLE_MICROPHONE),
                               make_jack(0x19, false, false, ROLE_MICROPHONE), make_jack(0x1B, false, false, ROLE_HEADPHONES) };
    const std::vector<Jack> windows = { make_jack(0, true, true, ROLE_HEADPHONES, 4), make_jack(0, true, false, ROLE_SPEAKERS, 4),
                                        make_jack(0, true, true, ROLE_MICROPHONE, 9) };
    std::vector<Jack> placed = pins;
    place_connectors(placed, windows);
    check(placed[0].located && !placed[0].front && placed[0].color == 4, "the speakers are at the back", placed[0].front);
    check(placed[3].located && placed[3].front && placed[3].color == 4, "the headphones are at the front", placed[3].front);
    check(placed[2].located && placed[2].front && placed[2].color == 9, "the front microphone takes the place that Windows gives", placed[2].front);
    check(placed[1].located && !placed[1].front, "the other microphone is at the back", placed[1].front);
    check(placed[1].widget == 0x18 && placed[1].role == ROLE_MICROPHONE, "placing changes nothing else", placed[1].widget);

    placed = pins;
    place_connectors(placed, {});
    check(std::none_of(placed.begin(), placed.end(), [](const Jack& j) { return j.located; }), "without help from Windows no place is made up", 0);
    placed = { make_jack(0x14, true, true, ROLE_SPEAKERS, 3) };
    place_connectors(placed, windows);
    check(placed[0].front && placed[0].color == 3, "what the driver says wins", placed[0].color);
}

int main(int argc, char** argv)
{
    run_checks();
    run_config_size_checks();
    run_limiter_checks();
    run_mixer_checks();
    run_presets_checks();
    run_diagnostics_checks();
    run_tray_checks();
    run_window_fit_checks();
    run_list_checks();
    run_flat_fallback_checks();
    run_row_hit_checks();
    run_accessibility_checks();
    run_theme_checks();
    run_mode_checks();
    run_loudness_checks();
    run_spectrum_checks();
    run_connector_checks();
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }

    const wchar_t* cfg_path = lighteq_config_path();
    LightEqConfig cfg = default_lighteq_config();
    if (argc > 1) {
        wchar_t wpath[MAX_PATH] = {};
        MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, wpath, MAX_PATH);
        if (!load_lighteq_config(wpath, &cfg)) {
            fprintf(stderr, "failed to load %s\n", argv[1]);
            return 1;
        }
    } else {
        load_lighteq_config(cfg_path, &cfg);
    }

    const double sr = 48000.0;
    const unsigned frames = 96000;
    const int channels = 2;
    std::vector<float> in(frames * channels);
    unsigned state = 123456789u;
    for (unsigned i = 0; i < frames * channels; i++) {
        state = state * 1664525u + 1013904223u;
        double noise = ((state >> 8) & 0xFFFF) / 65536.0 * 2.0 - 1.0;
        double t = (double)(i / channels) / sr;
        double tone = 0.15 * std::sin(2.0 * 3.14159265358979323846 * (40.0 + 4000.0 * t) * t);
        in[i] = (float)(0.05 * noise + tone * 0.25);
    }

    EqEngine eng;
    if (!eng.init(cfg, sr, channels)) {
        fprintf(stderr, "engine init failed\n");
        return 1;
    }
    std::vector<float> out(frames * channels);
    eng.process(out.data(), in.data(), frames);

    FILE* f = fopen("test_in.raw", "wb");
    if (f) { fwrite(in.data(), sizeof(float), in.size(), f); fclose(f); }
    f = fopen("test_out.raw", "wb");
    if (f) { fwrite(out.data(), sizeof(float), out.size(), f); fclose(f); }

    printf("inited: channels=%d preamp=%.4f ls_fc=%.3f ls_gain=%.3f bands=%zu\n",
           eng.channel_count(), cfg.preamp_db, cfg.lowshelf_fc, cfg.lowshelf_gain_db, cfg.bands.size());
    return 0;
}