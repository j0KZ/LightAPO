#include "apo_engine.h"
#include "eq_modes.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

const double kPi = 3.14159265358979323846;
const int kFirLength = 16384;
const int kBlockSize = 128;

} // namespace

EqEngine::EqEngine() = default;
EqEngine::~EqEngine() = default;

void EqEngine::fft(std::vector<Complex>& a, bool inverse)
{
    const int n = (int)a.size();
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            Complex t = a[i];
            a[i] = a[j];
            a[j] = t;
        }
    }

    for (int len = 2; len <= n; len <<= 1) {
        double ang = 2.0 * kPi / len * (inverse ? 1.0 : -1.0);
        Complex wlen{ std::cos(ang), std::sin(ang) };
        for (int i = 0; i < n; i += len) {
            Complex w{ 1.0, 0.0 };
            int half = len >> 1;
            for (int j = 0; j < half; j++) {
                Complex u = a[i + j];
                Complex v{ a[i + j + half].re * w.re - a[i + j + half].im * w.im,
                           a[i + j + half].re * w.im + a[i + j + half].im * w.re };
                a[i + j] = { u.re + v.re, u.im + v.im };
                a[i + j + half] = { u.re - v.re, u.im - v.im };
                w = { w.re * wlen.re - w.im * wlen.im, w.re * wlen.im + w.im * wlen.re };
            }
        }
    }
}

void EqEngine::fft_f(std::vector<ComplexF>& a, bool inverse)
{
    const int n = (int)a.size();
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            ComplexF t = a[i];
            a[i] = a[j];
            a[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = 2.0 * kPi / len * (inverse ? 1.0 : -1.0);
        ComplexF wlen{ (float)std::cos(ang), (float)std::sin(ang) };
        int half = len >> 1;
        for (int i = 0; i < n; i += len) {
            ComplexF w{ 1.0f, 0.0f };
            for (int j = 0; j < half; j++) {
                ComplexF u = a[i + j];
                ComplexF t = a[i + j + half];
                ComplexF v{ t.re * w.re - t.im * w.im, t.re * w.im + t.im * w.re };
                a[i + j] = { u.re + v.re, u.im + v.im };
                a[i + j + half] = { u.re - v.re, u.im - v.im };
                w = { w.re * wlen.re - w.im * wlen.im, w.re * wlen.im + w.im * wlen.re };
            }
        }
    }
}

void EqEngine::design_low_shelf(double gain_db, double fc, double sampleRate, Biquad* bq)
{
    // Matches Equalizer APO's "LS" filter: corner frequency with default slope S=0.9.
    const double s = 0.9;
    double center_factor = std::pow(10.0, std::fabs(gain_db) / 80.0 / s);
    // At or above Nyquist the biquad becomes unstable.
    double f = std::min(fc * center_factor, 0.49 * sampleRate);

    double A = std::pow(10.0, gain_db / 40.0);
    double omega = 2.0 * kPi * f / sampleRate;
    double sn = std::sin(omega);
    double cs = std::cos(omega);
    double alpha = sn / 2.0 * std::sqrt((A + 1.0 / A) * (1.0 / s - 1.0) + 2.0);
    double beta = 2.0 * std::sqrt(A) * alpha;

    double b0 = A * ((A + 1.0) - (A - 1.0) * cs + beta);
    double b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cs);
    double b2 = A * ((A + 1.0) - (A - 1.0) * cs - beta);
    double a0 = (A + 1.0) + (A - 1.0) * cs + beta;
    double a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cs);
    double a2 = (A + 1.0) + (A - 1.0) * cs - beta;

    bq->b0 = b0 / a0;
    bq->b1 = b1 / a0;
    bq->b2 = b2 / a0;
    bq->a1 = a1 / a0;
    bq->a2 = a2 / a0;
    bq->x1 = bq->x2 = bq->y1 = bq->y2 = 0.0;
}

double EqEngine::gain_at(const std::vector<EqBand>& bands, double freq)
{
    if (bands.empty())
        return 0.0;
    if (freq <= bands.front().freq)
        return bands.front().gain;
    if (freq >= bands.back().freq)
        return bands.back().gain;

    size_t lo = 0, hi = bands.size() - 1;
    while (hi - lo > 1) {
        size_t mid = (lo + hi) / 2;
        if (bands[mid].freq <= freq)
            lo = mid;
        else
            hi = mid;
    }
    const EqBand& left = bands[lo];
    const EqBand& right = bands[hi];
    if (left.gain == right.gain)
        return left.gain;
    double t = (std::log(freq) - std::log(left.freq)) /
               (std::log(right.freq) - std::log(left.freq));
    return left.gain + t * (right.gain - left.gain);
}

void EqEngine::generate_minphase_fir(const std::vector<EqBand>& bands, double sampleRate,
                                     std::vector<double>* fir)
{
    const int N = kFirLength;
    const int M = 2 * N;
    std::vector<Complex> freq(M, { 0.0, 0.0 });
    std::vector<Complex> time(M, { 0.0, 0.0 });

    for (int i = 0; i < N; i++) {
        double f = i * sampleRate / (double)M;
        double db = gain_at(bands, f);
        double g = std::pow(10.0, db / 20.0);
        freq[i].re = g;
        freq[N * 2 - i - 1].re = g;
    }

    // Minimum-phase spectrum from magnitude (cepstral method, same as Equalizer APO GraphicEQ).
    const double threshold = std::pow(10.0, -100.0 / 20.0);
    const double log_threshold = std::log(threshold);
    for (int i = 0; i < M; i++) {
        double mag = freq[i].re;
        freq[i].re = (mag < threshold) ? log_threshold : std::log(mag);
        freq[i].im = 0.0;
    }

    time = freq;
    fft(time, true);
    for (int i = 0; i < M; i++) {
        time[i].re /= M;
        time[i].im /= M;
    }
    for (int i = 1; i < N; i++) {
        time[i].re += time[M - i].re;
        time[i].im -= time[M - i].im;
        time[M - i] = { 0.0, 0.0 };
    }
    time[N].im *= -1.0;

    freq = time;
    fft(freq, false);
    for (int i = 0; i < M; i++) {
        double eR = std::exp(freq[i].re);
        freq[i].re = eR * std::cos(freq[i].im);
        freq[i].im = eR * std::sin(freq[i].im);
    }

    time = freq;
    fft(time, true);
    fir->assign(N, 0.0);
    for (int i = 0; i < N; i++) {
        double v = time[i].re / M;
        double factor = 0.5 * (1.0 + std::cos(2.0 * kPi * i / (double)M));
        (*fir)[i] = v * factor;
    }
}

bool EqEngine::init(const LightEqConfig& config, double sampleRate, int channels)
{
    LightEqConfig cfg = config;
    clamp_lighteq_config(&cfg);
    if (channels <= 0 || !(sampleRate > 0.0))
        return false;

    sample_rate_ = sampleRate;
    channels_ = channels;
    bypass_ = !cfg.enabled;
    delay_only_ = false;

    limiter_enabled_ = cfg.limiter_enabled;
    if (limiter_enabled_)
        limiter_.init(sampleRate, channels_, cfg.limiter_ceiling_db, cfg.limiter_lookahead_ms,
                      cfg.limiter_release_ms);
    frame_buf_.assign((size_t)channels_, 0.0f);

    if (bypass_) {
        has_ls_ = false;
        has_graphic_ = false;
        preamp_gain_ = 1.0;
        fir_.clear();
        h_spec_.clear();
        partitions_ = 0;
        block_size_ = kBlockSize;
        fft_size_ = block_size_ * 2;
        ch_.assign(channels_, ChannelState());
        for (auto& c : ch_) {
            c.bypass_delay.assign(block_size_ - 1, 0.0f);
            c.bypass_pos = 0;
        }
        return true;
    }
    preamp_gain_ = std::pow(10.0, cfg.preamp_db / 20.0);

    has_ls_ = std::fabs(cfg.lowshelf_gain_db) > 1e-9 && cfg.lowshelf_fc > 0.0;
    if (has_ls_)
        design_low_shelf(cfg.lowshelf_gain_db, cfg.lowshelf_fc, sampleRate, &ls_proto_);
    else {
        ls_proto_ = Biquad();
        ls_proto_.reset();
    }

    const std::vector<EqBand> bands = cfg.curve.empty() ? eq_played_bands(cfg) : cfg.curve;
    bool graphic_flat = !bands.empty();
    for (const EqBand& b : bands) {
        if (std::fabs(b.gain) > 1e-9) {
            graphic_flat = false;
            break;
        }
    }
    has_graphic_ = !bands.empty() && !graphic_flat;
    delay_only_ = !bands.empty() && graphic_flat;
    fir_.clear();
    h_spec_.clear();
    partitions_ = 0;
    if (has_graphic_) {
        generate_minphase_fir(bands, sampleRate, &fir_);
        block_size_ = kBlockSize;
        fft_size_ = block_size_ * 2;
        partitions_ = (kFirLength + block_size_ - 1) / block_size_;
        // The signals are real, so bins above block_size_ mirror the ones below: keep only 0..block_size_.
        const int bins = block_size_ + 1;
        h_spec_.assign((size_t)partitions_ * bins, { 0.0f, 0.0f });
        scratch_x_.assign(fft_size_, { 0.0f, 0.0f });
        scratch_y_.assign(fft_size_, { 0.0f, 0.0f });

        std::vector<Complex> tmp(fft_size_);
        for (int p = 0; p < partitions_; p++) {
            std::fill(tmp.begin(), tmp.end(), Complex{ 0.0, 0.0 });
            int base = p * block_size_;
            for (int k = 0; k < block_size_ && base + k < kFirLength; k++)
                tmp[k].re = fir_[base + k];
            fft(tmp, false);
            ComplexF* dst = &h_spec_[(size_t)p * bins];
            for (int k = 0; k < bins; k++)
                dst[k] = { (float)tmp[k].re, (float)tmp[k].im };
        }
    } else if (delay_only_) {
        // Flat graphic curve: skip the FIR convolution but keep the same latency.
        block_size_ = kBlockSize;
        fft_size_ = block_size_ * 2;
    }

    ch_.assign(channels_, ChannelState());
    for (auto& c : ch_) {
        c.ls = ls_proto_;
        c.ls.reset();
        c.in_count = 0;
        if (has_graphic_) {
            c.in_block.assign(block_size_, 0.0);
            c.xhist.assign((size_t)partitions_ * (block_size_ + 1), ComplexF{ 0.0f, 0.0f });
            c.hist_write = 0;
            c.tail.assign(block_size_, 0.0);
            c.out_cap = block_size_ * 4;
            c.out_ring.assign(c.out_cap, 0.0);
            c.out_head = 0;
            c.out_count = 0;
        } else if (delay_only_) {
            c.bypass_delay.assign(block_size_ - 1, 0.0f);
            c.bypass_pos = 0;
        }
    }
    return true;
}

void EqEngine::reset()
{
    for (auto& c : ch_) {
        c.ls = ls_proto_;
        c.ls.reset();
        c.in_count = 0;
        if (bypass_ || delay_only_) {
            std::fill(c.bypass_delay.begin(), c.bypass_delay.end(), 0.0f);
            c.bypass_pos = 0;
        }
        if (has_graphic_) {
            std::fill(c.in_block.begin(), c.in_block.end(), 0.0);
            std::fill(c.xhist.begin(), c.xhist.end(), ComplexF{ 0.0f, 0.0f });
            c.hist_write = 0;
            std::fill(c.tail.begin(), c.tail.end(), 0.0);
            c.out_head = 0;
            c.out_count = 0;
        }
    }
    if (limiter_enabled_)
        limiter_.reset();
    std::fill(frame_buf_.begin(), frame_buf_.end(), 0.0f);
}

void EqEngine::process_block(ChannelState& ch)
{
    const int M = fft_size_;
    const int B = block_size_;
    const int P = partitions_;
    const int bins = B + 1;

    std::vector<ComplexF>& x = scratch_x_;
    std::vector<ComplexF>& y = scratch_y_;
    for (int k = 0; k < M; k++) {
        x[k] = { 0.0f, 0.0f };
        y[k] = { 0.0f, 0.0f };
    }
    for (int i = 0; i < B; i++)
        x[i].re = (float)ch.in_block[i];
    fft_f(x, false);

    int w = ch.hist_write;
    memcpy(&ch.xhist[(size_t)w * bins], x.data(), sizeof(ComplexF) * bins);

    for (int p = 0; p < P; p++) {
        int idx = w - p;
        if (idx < 0)
            idx += P;
        const ComplexF* xp = &ch.xhist[(size_t)idx * bins];
        const ComplexF* hp = &h_spec_[(size_t)p * bins];
        for (int k = 0; k < bins; k++) {
            y[k].re += hp[k].re * xp[k].re - hp[k].im * xp[k].im;
            y[k].im += hp[k].re * xp[k].im + hp[k].im * xp[k].re;
        }
    }

    for (int k = 1; k < B; k++)
        y[M - k] = { y[k].re, -y[k].im };
    fft_f(y, true);
    const double scale = 1.0 / M;
    for (int i = 0; i < B; i++) {
        double v = (double)y[i].re * scale + ch.tail[i];
        ch.tail[i] = (double)y[B + i].re * scale;
        int slot = ch.out_head + ch.out_count;
        if (slot >= ch.out_cap)
            slot -= ch.out_cap;
        ch.out_ring[slot] = v;
        ch.out_count++;
    }
    ch.hist_write = (w + 1) % P;
}

void EqEngine::process(float* out, const float* in, unsigned frames)
{
    if (channels_ <= 0)
        return;
    const int chn = channels_;
    if (bypass_) {
        const int delay = block_size_ - 1;
        if (delay <= 0) {
            if (out != in)
                memcpy(out, in, (size_t)frames * chn * sizeof(float));
            return;
        }
        for (unsigned f = 0; f < frames; f++) {
            const float* ip = in + (size_t)f * chn;
            float* op = out + (size_t)f * chn;
            for (int c = 0; c < chn; c++) {
                ChannelState& st = ch_[c];
                float x = std::isfinite(ip[c]) ? ip[c] : 0.0f;
                float y = st.bypass_delay[st.bypass_pos];
                st.bypass_delay[st.bypass_pos] = x;
                st.bypass_pos++;
                if (st.bypass_pos >= delay)
                    st.bypass_pos = 0;
                frame_buf_[c] = y;
            }
            apply_limiter(op);
        }
        return;
    }
    for (unsigned f = 0; f < frames; f++) {
        const float* ip = in + (size_t)f * chn;
        float* op = out + (size_t)f * chn;
        for (int c = 0; c < chn; c++) {
            // One NaN/Inf sample would stay in the filter state forever.
            double x = std::isfinite(ip[c]) ? (double)ip[c] * preamp_gain_ : 0.0;
            ChannelState& st = ch_[c];
            if (has_ls_)
                x = st.ls.process(x);

            double y = x;
            if (has_graphic_) {
                st.in_block[st.in_count++] = x;
                if (st.in_count >= block_size_) {
                    process_block(st);
                    st.in_count = 0;
                }
                if (st.out_count > 0) {
                    y = st.out_ring[st.out_head];
                    st.out_head++;
                    if (st.out_head >= st.out_cap)
                        st.out_head = 0;
                    st.out_count--;
                } else {
                    y = 0.0;
                }
            } else if (delay_only_) {
                y = st.bypass_delay[st.bypass_pos];
                st.bypass_delay[st.bypass_pos] = (float)x;
                st.bypass_pos++;
                if (st.bypass_pos >= block_size_ - 1)
                    st.bypass_pos = 0;
            }
            frame_buf_[c] = (float)y;
        }
        apply_limiter(op);
    }
}

void EqEngine::apply_limiter(float* out_frame)
{
    if (limiter_enabled_)
        limiter_.process_frame(frame_buf_.data());
    std::copy(frame_buf_.begin(), frame_buf_.end(), out_frame);
}

float EqEngine::current_limiter_gr_db() const
{
    if (!limiter_enabled_ || limiter_.gain() >= 0.999999)
        return 0.0f;
    return (float)(20.0 * std::log10(limiter_.gain()));
}
