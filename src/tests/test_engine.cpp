#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

#include "apo_engine.h"
#include "config_format.h"
#include "preset_utils.h"
#include "presets_logic.h"
#include "update_check.h"
#include "mixer_logic.h"
#include "diagnostics_logic.h"
#include "flat_fallback.h"
#include "tray_logic.h"
#include "hit_test.h"
#include "app_version.h"
#include "recordings_window_logic.h"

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
    check(preset_close_hit(596, 14) && preset_close_hit(660, 44) && !preset_close_hit(595, 14) &&
          !preset_close_hit(660, 45), "preset close button hit area", 0.0);
    check(preset_btn_at(20, 482) == PA_SAVE && preset_btn_at(104, 514) == PA_SAVE &&
          preset_btn_at(105, 514) == 0 && preset_btn_at(112, 482) == PA_SAVE_AS &&
          preset_btn_at(230, 482) == PA_RENAME && preset_btn_at(422, 514) == PA_DELETE &&
          preset_btn_at(430, 490) == 0, "preset action buttons hit area", 0.0);
    check(preset_btn_disabled("Default", PA_RENAME) && preset_btn_disabled("Default", PA_DELETE) &&
          !preset_btn_disabled("Default", PA_SAVE) && !preset_btn_disabled("Rock", PA_RENAME),
          "preset buttons disabled on Default", 0.0);
    check(preset_action_status(PA_SAVE, PresetActionResult::Done, "x") == "Preset saved" &&
          preset_action_status(PA_SAVE_AS, PresetActionResult::Done, "x") == "Preset saved" &&
          preset_action_status(PA_RENAME, PresetActionResult::Done, "x") == "Preset renamed" &&
          preset_action_status(PA_DELETE, PresetActionResult::Done, "x") == "Preset deleted",
          "preset status confirms completed actions", 0.0);
    check(preset_action_status(PA_SAVE, PresetActionResult::Cancelled, "x").empty() &&
          preset_action_status(PA_DELETE, PresetActionResult::Cancelled, "x").empty(),
          "preset status stays empty after a cancelled action", 0.0);
    check(preset_action_status(PA_RENAME, PresetActionResult::Failed, "Could not rename preset") ==
          "Could not rename preset", "preset status shows why an action failed", 0.0);
    check(preset_slot_at(20, kPresetListY, kPresetLeftX, kPresetLeftW) == 0 &&
          preset_slot_at(326, kPresetListY + kPresetRowPitch, kPresetLeftX, kPresetLeftW) == 1 &&
          preset_slot_at(327, kPresetListY, kPresetLeftX, kPresetLeftW) == -1 &&
          preset_slot_at(100, kPresetListY + kPresetRowH, kPresetLeftX, kPresetLeftW) == 0 &&
          preset_slot_at(100, kPresetListY + kPresetRowH + 1, kPresetLeftX, kPresetLeftW) == -1 &&
          preset_slot_at(100, kPresetListY + 7 * kPresetRowPitch, kPresetLeftX, kPresetLeftW) == 7 &&
          preset_slot_at(100, kPresetListY + 8 * kPresetRowPitch, kPresetLeftX, kPresetLeftW) == -1,
          "preset list slots map click rows", 0.0);
    check(preset_clamp_scroll(20, 99) == 12 && preset_clamp_scroll(20, -3) == 0 &&
          preset_clamp_scroll(5, 4) == 0 && preset_clamp_scroll(8, 0) == 0,
          "preset scroll clamps to list bounds", 0.0);
    check(preset_scroll_thumb_h(20) == kPresetScrollH * kPresetVisibleRows / 20 &&
          preset_scroll_thumb_h(4) == kPresetScrollH,
          "preset scrollbar thumb scales with list length", 0.0);
    check(preset_scroll_thumb_y(20, 0) == kPresetScrollTop &&
          preset_scroll_thumb_y(20, 12) == kPresetScrollTop + kPresetScrollH - preset_scroll_thumb_h(20),
          "preset scrollbar thumb follows scroll offset", 0.0);
    check(preset_scrollbar_hit(kPresetScrollX, kPresetScrollTop + 10, 20, kPresetScrollX) &&
          !preset_scrollbar_hit(kPresetScrollX, kPresetScrollTop + 10, 8, kPresetScrollX),
          "preset scrollbar appears only when the list overflows", 0.0);
    check(preset_scroll_from_y(kPresetScrollTop + kPresetScrollH, 20) == 12,
          "preset scrollbar drag maps rows to scroll offset", 0.0);

    std::vector<std::string> paths = {
        "C:\\h\\Rock\\20261222-101010.txt",
        "C:\\h\\Rock\\20261222-111111.txt",
        "C:\\h\\Rock\\20261221-090000.txt",
    };
    std::vector<PresetHistoryEntry> hist = build_preset_history("Rock", paths);
    check(hist.size() == 3 && hist[0].path == paths[0] &&
          hist[0].label == "Rock - 2026-12-22 *1" &&
          hist[1].label == "Rock - 2026-12-22 *2" &&
          hist[2].label == "Rock - 2026-12-21",
          "preset history labels duplicate days", (double)hist.size());
    std::vector<std::string> many(25);
    for (int i = 0; i < 25; i++)
        many[(size_t)i] = "C:\\h\\Rock\\20261222-1010" + std::to_string(i) + ".txt";
    check(build_preset_history("Rock", many).size() == 20, "preset history caps at 20 entries", 0.0);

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
    check(rows.size() == 7 && rows[0].header && rows[0].label == "YOUR PRESETS (2)" &&
          !rows[1].header && rows[1].label == "Alpha" && rows[1].profile_index == 0 &&
          rows[2].label == "GPRO" && rows[2].profile_index == 1 &&
          rows[3].header && rows[3].label == "DEFAULT PRESETS (3)" &&
          rows[4].label == "Default" && rows[4].profile_index == 2 &&
          rows[5].label == "Jazz" && rows[6].label == "Rock",
          "preset window rows insert user and default section headers", 0.0);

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
    const std::string profile = "C:\\Profile\\Example";
    check(sanitize_report_paths("C:\\Profile\\Example\\lightapo.log", profile) ==
              "%USERPROFILE%\\lightapo.log",
          "diagnostics redacts the user profile path", 0.0);
    check(sanitize_report_paths("c:\\profile\\example\\a and C:\\PROFILE\\EXAMPLE\\b", profile) ==
              "%USERPROFILE%\\a and %USERPROFILE%\\b",
          "diagnostics redaction is case-insensitive and repeated", 0.0);
    check(sanitize_report_paths("C:\\Other\\file", profile) == "C:\\Other\\file" &&
              sanitize_report_paths("C:\\Profile\\Example\\lightapo.log", "") ==
                  "C:\\Profile\\Example\\lightapo.log",
          "diagnostics redaction keeps non-matching text and empty profiles", 0.0);

    check(format_unix_time(0) == "never", "diagnostics time zero renders never", 0.0);
    const unsigned long stamp = 1700000000ul;
    time_t tt = (time_t)stamp;
    tm local = {};
    char expected_time[64] = {};
    bool formatted = localtime_s(&local, &tt) == 0 &&
                     strftime(expected_time, sizeof(expected_time), "%Y-%m-%d %H:%M:%S",
                              &local) > 0;
    check(formatted && format_unix_time(stamp) == expected_time,
          "diagnostics timestamp uses local date and time format", 0.0);

    check(tail_of_text("line1\nline2\nline3\n", 1024, 40) == "line1\nline2\nline3",
          "log tail trims trailing newlines", 0.0);
    check(tail_of_text("aaaa\nbbbb\ncccc\n", 10, 40) == "cccc",
          "log tail keeps the last bytes and drops the partial first line", 0.0);
    check(tail_of_text("l1\nl2\nl3\nl4\nl5\n", 1024, 2) == "l4\nl5",
          "log tail keeps the last requested lines", 0.0);
    check(tail_of_text("", 64, 5) == "(empty)" &&
              tail_of_text("\n\r\n", 64, 5) == "(empty)",
          "log tail reports empty content", 0.0);

    std::vector<AudioEndpointSnapshot> endpoints(2);
    endpoints[0].guid = "{GUID-1}";
    endpoints[0].state = 1;
    endpoints[0].lightapo = true;
    endpoints[0].name = "Speakers\tFront\nLine2";
    endpoints[0].efx = "EFX-CLSID";
    endpoints[1].guid = "{GUID-2}";
    endpoints[1].state = 0xFFFFFFFEul;
    std::string endpoint_text = format_audio_endpoints(endpoints);
    const std::string expected_endpoints =
        "Endpoint {GUID-1} | state=1 | LightAPO=yes | name=Speakers Front Line2 | "
        "EFX=EFX-CLSID | SFX=(none)\n"
        "Endpoint {GUID-2} | state=4294967294 | LightAPO=no | name=(unknown) | "
        "EFX=(none) | SFX=(none)\n";
    check(endpoint_text == expected_endpoints,
          "diagnostics endpoint lines render state, driver and labels", 0.0);
    check(format_audio_endpoints(std::vector<AudioEndpointSnapshot>()) ==
              "Endpoints: none found\n",
          "diagnostics endpoint list reports none found", 0.0);

    DiagnosticsSnapshot s;
    s.exe_path = "C:\\Profile\\Example\\App\\LightAPO.exe";
    s.data_dir = "C:\\ProgramData\\LightAPO";
    s.os_name = "Windows 11";
    s.os_display = "23H2";
    s.os_build = "22631";
    s.os_ubr = 3155;
    s.locale = "en-US";
    s.ui_scale = 1.25;
    s.dark = true;
    s.eq_enabled = true;
    s.preamp_db = -2.5;
    s.lowshelf_gain_db = 3.0;
    s.lowshelf_fc = 80.0;
    s.band_count = 31;
    s.limiter_enabled = true;
    s.limiter_ceiling_db = -1.0;
    s.limiter_release_ms = 0.0;
    s.profile = "Default";
    s.profile_count = 3;
    s.clip_guard = true;
    s.startup_enabled = false;
    s.minimize_on_close = true;
    s.always_on_top = false;
    s.start_minimized = false;
    s.remember_pos = true;
    s.mpo_disabled = false;
    s.realtek_detected = true;
    s.driver_name = "Realtek Audio";
    s.driver_version = "6.0.1.0";
    s.mic_available = true;
    s.realtek_popup_disabled = true;
    s.connector_count = 4;
    s.pin_config_present = true;
    s.mic_format_ok = true;
    s.mic_sample_rate = 48000;
    s.mic_bits = 24;
    s.mic_channels = 2;
    s.mic_boost_db = 10.0;
    s.recorder_source = "Stereo mix";
    s.rec_auto_level = true;
    s.rec_mic_db = 0.0;
    s.rec_stereo_db = -1.5;
    s.dll_path_present = true;
    s.dll_path = "C:\\Program Files\\LightAPO\\LightAPO.dll";
    s.dll_exists = true;
    s.apo_registered = true;
    s.endpoints_text = "Endpoint A\n";
    s.update_auto = true;
    s.update_checking = false;
    s.update_error = false;
    s.update_available = true;
    s.update_checked = true;
    s.update_last_check = 0;
    s.update_latest = "9.9.9";
    s.update_url = "https://github.com/LightSuite/LightAPO/releases/tag/v9.9.9";
    s.log_tail = "LOG LINE";
    s.install_tail = "INSTALL LINE";
    s.user_profile = profile;

    const std::string report = build_diagnostics_report_text(s);
    bool order_ok = true;
    size_t last = 0;
    for (const char* token : { "LightAPO diagnostics\n", "====================\n",
                               "Version: ", "Executable: ", "Data directory: ",
                               "\n[Settings]\n", "\n[Realtek / audio]\n",
                               "\n[APO registration]\n", "\n[Updates]\n",
                               "\n[lightapo.log tail]\n", "\n[install.log tail]\n" }) {
        size_t pos = report.find(token);
        if (pos == std::string::npos || pos < last)
            order_ok = false;
        else
            last = pos;
    }
    check(order_ok, "diagnostics report keeps sections in order", 0.0);
    check(report.find("Executable: %USERPROFILE%\\App\\LightAPO.exe\n") != std::string::npos &&
              report.find(profile) == std::string::npos,
          "diagnostics report redacts paths after assembly", 0.0);
    check(report.find("OS: Windows 11 23H2 build 22631.3155\n") != std::string::npos &&
              report.find("Locale: en-US | UI scale: 1.25 | Theme: dark | DPI-aware x64\n") !=
                  std::string::npos,
          "diagnostics report renders OS and locale header", 0.0);
    check(report.find("EQ: enabled | preamp=-2.50 dB | low shelf=3.00 dB @ 80 Hz | bands=31\n") !=
                  std::string::npos &&
              report.find("Limiter: on | ceiling=-1 dB | release=auto\n") != std::string::npos &&
              report.find("Profile: Default | profiles available: 3\n") != std::string::npos,
          "diagnostics report renders EQ, limiter and profile settings", 0.0);
    check(report.find("Auto clip: on | Startup: off | Close to tray: on | Always on top: off\n") !=
                  std::string::npos &&
              report.find("Start minimized: off | Remember position: on | MPO disabled: no\n") !=
                  std::string::npos,
          "diagnostics report renders toggle settings", 0.0);
    check(report.find("Realtek driver detected: yes | name=Realtek Audio | version=6.0.1.0\n") !=
                  std::string::npos &&
              report.find("Mic page available: yes | popup disabled: yes | connectors: 4\n") !=
                  std::string::npos &&
              report.find("PinConfigOverrideVerbs key: present\n") != std::string::npos &&
              report.find("Mic format: 48000 Hz 24-bit 2 ch | mic boost: 10.0 dB\n") !=
                  std::string::npos &&
              report.find("Recorder: source=Stereo mix | auto-level=on | "
                          "mic=0.0 dB | stereo=-1.5 dB\n") != std::string::npos,
          "diagnostics report renders Realtek and recorder state", 0.0);
    check(report.find("CLSID DLL: C:\\Program Files\\LightAPO\\LightAPO.dll | exists: yes\n") !=
                  std::string::npos &&
              report.find("AudioProcessingObjects key: present\n") != std::string::npos &&
              report.find("Endpoint A\n") > report.find("\n[APO registration]\n") &&
              report.find("Endpoint A\n") < report.find("\n[Updates]\n"),
          "diagnostics report renders APO registration and endpoints", 0.0);
    check(report.find("Auto check: on | checking: no | last result: update available\n") !=
                  std::string::npos &&
              report.find("Last check: never | latest known: 9.9.9 | current: " +
                          std::string(LIGHTAPO_VERSION_ANSI) + "\n") != std::string::npos &&
              report.find("Release URL: https://github.com/LightSuite/LightAPO/releases/tag/v9.9.9\n") !=
                  std::string::npos,
          "diagnostics report renders update state and release URL", 0.0);
    const std::string tail =
        "\n[lightapo.log tail]\nLOG LINE\n\n[install.log tail]\nINSTALL LINE\n";
    check(report.size() >= tail.size() &&
              report.compare(report.size() - tail.size(), tail.size(), tail) == 0,
          "diagnostics report appends both log tails last", 0.0);

    DiagnosticsSnapshot u = s;
    u.update_auto = false;
    u.update_checking = true;
    u.update_available = false;
    u.update_checked = false;
    u.update_error = false;
    u.update_url.clear();
    const std::string unchecked = build_diagnostics_report_text(u);
    check(unchecked.find("Auto check: off | checking: yes | last result: not checked\n") !=
                  std::string::npos &&
              unchecked.find("Release URL: ") == std::string::npos,
          "diagnostics renders unchecked update state without URL", 0.0);
    u.update_checking = false;
    u.update_checked = true;
    check(build_diagnostics_report_text(u).find(
              "Auto check: off | checking: no | last result: up to date\n") != std::string::npos,
          "diagnostics renders up-to-date update state", 0.0);
    u.update_error = true;
    u.update_available = true;
    check(build_diagnostics_report_text(u).find(
              "Auto check: off | checking: no | last result: error\n") != std::string::npos,
          "diagnostics renders update error state", 0.0);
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
    check(strcmp(item.label, "Stereo mix") == 0 && item.checked && item.enabled,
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
          strcmp(tray_menu_item_state(TRAY_CMD_MIXER, flags, 0).label, "Mixer...") == 0 &&
          strcmp(tray_menu_item_state(TRAY_CMD_SETTINGS, flags, 0).label, "More...") == 0 &&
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

static void run_recordings_checks()
{
    check(!recwin_has_scrollbar(kRecWinVisibleRows),
          "recordings list hides the scrollbar when rows fit", 0.0);
    check(recwin_has_scrollbar(kRecWinVisibleRows + 1),
          "recordings list shows the scrollbar when rows overflow", 0.0);
    check(recwin_scroll_thumb_h(kRecWinVisibleRows) == kRecWinScrollH,
          "recordings thumb fills the track without overflow",
          (double)recwin_scroll_thumb_h(kRecWinVisibleRows));
    check(recwin_scroll_thumb_h(20) == kRecWinScrollH * kRecWinVisibleRows / 20,
          "recordings thumb height scales with the item count",
          (double)recwin_scroll_thumb_h(20));
    check(recwin_scroll_thumb_h(10000) == 28,
          "recordings thumb keeps a minimum height", (double)recwin_scroll_thumb_h(10000));

    check(recwin_scroll_thumb_y(20, 0) == kRecWinScrollTop,
          "recordings thumb starts at the top", (double)recwin_scroll_thumb_y(20, 0));
    const int thumb20 = recwin_scroll_thumb_h(20);
    check(recwin_scroll_thumb_y(20, 12) == kRecWinScrollTop + kRecWinScrollH - thumb20,
          "recordings thumb ends at the bottom", (double)recwin_scroll_thumb_y(20, 12));
    check(recwin_scroll_thumb_y(20, 6) == kRecWinScrollTop + (kRecWinScrollH - thumb20) / 2,
          "recordings thumb follows the middle scroll offset",
          (double)recwin_scroll_thumb_y(20, 6));
    check(recwin_scroll_thumb_y(5, 3) == kRecWinScrollTop,
          "recordings thumb stays at the top without overflow",
          (double)recwin_scroll_thumb_y(5, 3));

    check(recwin_scrollbar_hit(kRecWinScrollX, kRecWinScrollTop, 9),
          "recordings scrollbar accepts a click on the track", 0.0);
    check(!recwin_scrollbar_hit(kRecWinScrollX, kRecWinScrollTop, 8),
          "recordings scrollbar ignores clicks when hidden", 0.0);
    check(!recwin_scrollbar_hit(kRecWinScrollX - 5, kRecWinScrollTop, 9),
          "recordings scrollbar rejects clicks left of the track", 0.0);
    check(recwin_scrollbar_hit(kRecWinScrollX + kRecWinScrollW + 4,
                               kRecWinScrollTop + kRecWinScrollH, 9),
          "recordings scrollbar hit area is inclusive", 0.0);

    check(recwin_scroll_from_y(kRecWinScrollTop, 20) == 0,
          "recordings scroll from y maps the top to zero", 0.0);
    check(recwin_scroll_from_y(kRecWinScrollTop + kRecWinScrollH, 20) == 12,
          "recordings scroll from y maps the bottom to the end", 0.0);
    const int mid_y = kRecWinScrollTop + thumb20 / 2 + (kRecWinScrollH - thumb20) / 2;
    check(recwin_scroll_from_y(mid_y, 20) == 6,
          "recordings scroll from y maps the middle", (double)recwin_scroll_from_y(mid_y, 20));
    check(recwin_scroll_from_y(-1000, 20) == 0 &&
          recwin_scroll_from_y(10000, 20) == 12,
          "recordings scroll from y clamps out-of-range input", 0.0);
    check(recwin_scroll_from_y(kRecWinScrollTop, 5) == 0,
          "recordings scroll from y stays at zero without overflow", 0.0);

    check(recwin_clamp_scroll(-3, 20) == 0, "recordings scroll clamps below zero", 0.0);
    check(recwin_clamp_scroll(99, 20) == 12, "recordings scroll clamps past the end", 0.0);
    check(recwin_clamp_scroll(5, 20) == 5, "recordings scroll keeps valid offsets", 0.0);
    check(recwin_clamp_scroll(4, 5) == 0, "recordings scroll stays zero when rows fit", 0.0);

    check(recwin_slot_row_y(2, 2) == kRecWinListY,
          "recordings row y places the first visible row at the list top", 0.0);
    check(recwin_slot_row_y(1, 2) == -1,
          "recordings row y hides rows above the scroll offset", 0.0);
    check(recwin_slot_row_y(9, 2) == kRecWinListY + 7 * kRecWinRowPitch,
          "recordings row y places the last visible slot",
          (double)recwin_slot_row_y(9, 2));
    check(recwin_slot_row_y(10, 2) == -1,
          "recordings row y hides rows below the visible slots", 0.0);

    const int row_y = kRecWinListY + kRecWinRowPitch; // row 3 with scroll 2
    check(recwin_play_hit(454, row_y + 8, 3, 2) && recwin_play_hit(530, row_y + 38, 3, 2),
          "recordings play button hit area covers its row", 0.0);
    check(!recwin_play_hit(453, row_y + 8, 3, 2) &&
          !recwin_play_hit(454, row_y + 8, 1, 2),
          "recordings play button rejects misses and hidden rows", 0.0);
    check(recwin_copy_hit(390, row_y + 8, 3, 2) && recwin_copy_hit(446, row_y + 38, 3, 2),
          "recordings copy button hit area covers its row", 0.0);
    check(!recwin_copy_hit(447, row_y + 8, 3, 2) &&
          !recwin_copy_hit(390, row_y + 8, 10, 2),
          "recordings copy button rejects misses and hidden rows", 0.0);
    check(recwin_close_hit(464, 14) && recwin_close_hit(540, 44) &&
          !recwin_close_hit(541, 44) && !recwin_close_hit(464, 13),
          "recordings close button hit area matches the frame", 0.0);

    check(recwin_row_at(kRecWinRowX, kRecWinListY, 20, 2) == 2,
          "recordings row hit testing accounts for scroll", 0.0);
    check(recwin_row_at(kRecWinRowX + 10, kRecWinListY + 3 * kRecWinRowPitch + kRecWinRowH,
                        20, 2) == 5,
          "recordings row hit testing accepts the bottom of a row", 0.0);
    check(recwin_row_at(kRecWinRowX + 10, kRecWinListY + 3 * kRecWinRowPitch + kRecWinRowH + 1,
                        20, 2) == -1,
          "recordings row hit testing rejects the gap between rows", 0.0);
    check(recwin_row_at(kRecWinRowX - 1, kRecWinListY, 20, 2) == -1 &&
          recwin_row_at(kRecWinRowX + kRecWinRowW, kRecWinListY, 20, 2) == 2 &&
          recwin_row_at(kRecWinRowX + kRecWinRowW + 1, kRecWinListY, 20, 2) == -1,
          "recordings row hit testing uses the row horizontal bounds", 0.0);
    check(recwin_row_at(kRecWinRowX, kRecWinListY, 2, 2) == -1 &&
          recwin_row_at(kRecWinRowX, kRecWinListY + kRecWinVisibleRows * kRecWinRowPitch,
                        20, 2) == -1,
          "recordings row hit testing rejects indices out of range", 0.0);

    std::vector<RecordingEntry> items(3);
    items[0].name = "old";
    items[0].mtime = recording_filetime(0, 10);
    items[1].name = "new";
    items[1].mtime = recording_filetime(1, 0);
    items[2].name = "mid";
    items[2].mtime = recording_filetime(0, 20);
    sort_recordings(items);
    check(items[0].name == "new" && items[1].name == "mid" && items[2].name == "old",
          "recordings list sorts newest first", 0.0);
    check(recording_filetime(0x00000001u, 0x00000002u) == 0x0000000100000002ULL,
          "recordings file time combines high and low parts", 0.0);
    check(recording_list_should_add(false) && !recording_list_should_add(true),
          "recordings list skips directories", 0.0);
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

int main(int argc, char** argv)
{
    run_checks();
    run_config_size_checks();
    run_limiter_checks();
    run_mixer_checks();
    run_presets_checks();
    run_diagnostics_checks();
    run_tray_checks();
    run_recordings_checks();
    run_flat_fallback_checks();
    run_row_hit_checks();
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