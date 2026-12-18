#include "DrumSynthVoice.h"

#include <algorithm>
#include <cmath>

namespace loom::drumsynth
{

namespace
{
    constexpr float twoPi = 6.283185307f;
    constexpr float pi = 3.141592654f;
    constexpr float lnThousand = 6.907755279f;

    // A voice ends at -96 dB: 1.6 times its T60.
    constexpr float tailFactor = 1.6f;
    constexpr float endPadSeconds = 0.005f;
    // TR-808 metal ratios, from its six square oscillators.
    constexpr std::array<float, 6> metalRatios { 1.0f, 1.4826f, 1.8f, 2.546f, 2.63f, 3.897f };

    float polyBlep (float t, float dt) noexcept
    {
        if (t < dt)
        {
            t /= dt;
            return t + t - t * t - 1.0f;
        }
        if (t > 1.0f - dt)
        {
            t = (t - 1.0f) / dt;
            return t * t + t + t + 1.0f;
        }
        return 0.0f;
    }

    // Cut per knob tenth. Keeps the worst seed under -1 dBFS.
    // Other knobs at default; the output clipper catches the rest.
    struct Makeup
    {
        DrumType type;
        int knob;
        std::array<float, 11> db;
    };
    constexpr std::array<Makeup, 6> makeups { {
        { DrumType::Snare, 7, { -0.87f, -0.11f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f } },
        { DrumType::Rim, 5, { -0.27f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f } },
        { DrumType::Tom, 6, { -0.34f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f } },
        { DrumType::Clap, 5, { 0.0f, 0.0f, 0.0f, -0.45f, -0.75f, -0.94f, -1.07f, -1.15f, -1.2f, -1.23f, -1.24f } },
        { DrumType::Hat, 4, { 0.0f, 0.0f, 0.0f, 0.0f, -0.41f, -1.66f, -3.23f, -4.56f, -5.71f, -6.73f, -7.64f } },
        { DrumType::Cymbal, 5, { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -0.33f, -1.14f, -1.97f, -2.73f, -3.5f, -4.33f } },
    } };

    float makeupGain (DrumType type, const Knobs& knobs) noexcept
    {
        for (const auto& m : makeups)
        {
            if (m.type != type)
                continue;
            const float x = std::clamp (knobs[(size_t) m.knob], 0.0f, 1.0f) * 10.0f;
            const int i = std::min ((int) x, 9);
            const float db = m.db[(size_t) i] + (x - (float) i) * (m.db[(size_t) i + 1] - m.db[(size_t) i]);
            return std::exp2 (db * 0.16609640f);
        }
        return 1.0f;
    }

    float semitoneRatio (float semis) noexcept { return std::exp2 (semis * (1.0f / 12.0f)); }

    float advance (double& phase, float hz, float sr) noexcept
    {
        phase += (double) (hz / sr);
        phase -= std::floor (phase);
        return std::sin (twoPi * (float) phase);
    }
}

void Svf::set (float hz, float resonance, float sampleRate) noexcept
{
    const float fc = std::clamp (hz, 10.0f, sampleRate * 0.45f);
    g = std::tan (pi * fc / sampleRate);
    k = 2.0f - 1.9f * std::clamp (resonance, 0.0f, 1.0f);
    a1 = 1.0f / (1.0f + g * (g + k));
    a2 = g * a1;
    a3 = g * a2;
}

void Svf::process (float x) noexcept
{
    const float v3 = x - ic2;
    const float v1 = a1 * ic1 + a2 * v3;
    const float v2 = ic2 + a2 * ic1 + a3 * v3;
    ic1 = 2.0f * v1 - ic1;
    ic2 = 2.0f * v2 - ic2;
    lp = v2;
    bp = v1 * k;
    hp = x - k * v1 - v2;
}

void Decay::startTau (float tauSeconds, float sampleRate) noexcept
{
    value = 1.0f;
    coef = tauSeconds > 0.0f ? std::exp (-1.0f / (tauSeconds * sampleRate)) : 0.0f;
}

void Decay::startT60 (float t60Seconds, float sampleRate) noexcept
{
    startTau (t60Seconds / lnThousand, sampleRate);
}

float Square::next (float dt) noexcept
{
    phase += dt;
    if (phase >= 1.0f)
        phase -= 1.0f;
    float half = phase + 0.5f;
    if (half >= 1.0f)
        half -= 1.0f;
    return (phase < 0.5f ? 1.0f : -1.0f) + polyBlep (phase, dt) - polyBlep (half, dt);
}

void Metal::tune (float hz, float spread, float sampleRate) noexcept
{
    const float exponent = 1.0f + std::clamp (spread, 0.0f, 1.0f) * 0.3f;
    for (size_t j = 0; j < squares.size(); ++j)
        dts[j] = std::min (hz * std::pow (metalRatios[j], exponent), sampleRate * 0.45f) / sampleRate;
}

float Metal::next() noexcept
{
    float sum = 0.0f;
    for (size_t j = 0; j < squares.size(); ++j)
        sum += squares[j].next (dts[j]);
    return sum * (1.0f / 6.0f);
}

void Drive::set (float amount) noexcept
{
    gain = 1.0f + 4.0f * std::clamp (amount, 0.0f, 1.0f);
    norm = 1.0f / std::tanh (gain);
}

float Drive::operator() (float x) const noexcept
{
    return std::tanh (gain * x) * norm;
}

void DrumVoice::start (DrumType type, const Knobs& knobs, float pitchRatio, float sampleRate, uint32_t seed) noexcept
{
    drumType = type;
    sr = sampleRate > 0.0f ? sampleRate : 44100.0f;
    const auto& spec = typeSpecs[(size_t) type];
    outputGain = spec.outputGain;
    noise.state = seed != 0 ? seed : 22222u;

    const auto k = [&] (int i) { return std::clamp (knobs[(size_t) i], spec.knobs[(size_t) i].min, spec.knobs[(size_t) i].max); };
    const auto ms = [&] (int i) { return k (i) * 0.001f; };
    float seconds = 0.0f;

    switch (type)
    {
        case DrumType::Kick:
            kick = {};
            // A fixed seed keeps the noise click identical every hit.
            noise.state = 22222u;
            kick.sweepSemis = k (1);
            kick.sweep.startTau (ms (2) / 3.0f, sr);
            kick.amp.startT60 (ms (3), sr);
            kick.holdLeft = (int) (ms (4) * sr);
            kick.clickAmount = k (5);
            kick.click.startTau (0.0008f, sr);
            seconds = ms (4) + ms (3) * tailFactor;
            break;

        case DrumType::Snare:
            snare = {};
            snare.bend.startTau (0.012f, sr);
            snare.bendSemis = k (3);
            snare.toneA.startT60 (ms (1), sr);
            snare.toneB.startT60 (ms (1) * 0.6f, sr);
            snare.noise.startT60 (ms (5), sr);
            snare.high.set (1200.0f, 0.0f, sr);
            seconds = std::max (ms (1), ms (5)) * tailFactor;
            break;

        case DrumType::Clap:
        {
            clap = {};
            clap.numBursts = std::clamp ((int) std::lround (k (2)), 1, Clap::maxBursts);
            const float spacing = ms (3);
            float at = 0.0f;
            for (int b = 1; b < clap.numBursts; ++b)
            {
                at += spacing * (1.0f + 0.15f * noise.next());
                clap.starts[(size_t) b] = (int) (at * sr);
            }
            clap.burstCoef = std::exp (-3.0f / (spacing * sr));
            clap.tailCoef = std::exp (-lnThousand / (ms (4) * sr));
            clap.env.value = 1.0f;
            clap.env.coef = clap.numBursts > 1 ? clap.burstCoef : clap.tailCoef;
            seconds = at + ms (4) * tailFactor;
            break;
        }

        case DrumType::Rim:
            rim = {};
            rim.modeA.startT60 (ms (2), sr);
            rim.modeB.startT60 (ms (2) * 0.6f, sr);
            rim.click.startTau (0.0005f, sr);
            rim.clickAmount = k (3);
            seconds = ms (2) * tailFactor;
            break;

        case DrumType::Hat:
            hat = {};
            hat.env.startT60 (ms (1), sr);
            seconds = ms (1) * tailFactor;
            break;

        case DrumType::Cymbal:
            cymbal = {};
            cymbal.body.startT60 (ms (1), sr);
            cymbal.shimmer.startT60 (ms (2), sr);
            seconds = std::max (ms (1), ms (2)) * tailFactor;
            break;

        case DrumType::Tom:
            tom = {};
            tom.bendSemis = k (1);
            tom.bend.startTau (ms (2) / 3.0f, sr);
            tom.env.startT60 (ms (3), sr);
            tom.overtone.startT60 (ms (3) * 0.5f, sr);
            tom.skinEnv.startT60 (ms (3) * 0.3f, sr);
            seconds = ms (3) * tailFactor;
            break;

        case DrumType::Cowbell:
            cowbell = {};
            cowbell.snap = k (3);
            cowbell.snapEnv.startTau (0.012f, sr);
            cowbell.env.startT60 (ms (2), sr);
            // The snap rings to -96 dB in about 130 ms.
            seconds = std::max (ms (2) * tailFactor, 0.13f);
            break;
    }

    samplesLeft = std::max (1, (int) ((seconds + endPadSeconds) * sr));
    update (knobs, pitchRatio);
}

void DrumVoice::update (const Knobs& knobs, float pitchRatio) noexcept
{
    const auto& spec = typeSpecs[(size_t) drumType];
    const auto k = [&] (int i) { return std::clamp (knobs[(size_t) i], spec.knobs[(size_t) i].min, spec.knobs[(size_t) i].max); };
    const float ratio = std::max (0.0f, pitchRatio);
    outputGain = spec.outputGain * makeupGain (drumType, knobs);

    switch (drumType)
    {
        case DrumType::Kick:
            kick.hz = k (0) * ratio;
            kick.lpCoef = 1.0f - std::exp (-twoPi * k (6) / sr);
            kick.drive.set (k (7));
            break;

        case DrumType::Snare:
            snare.hz = k (0) * ratio;
            snare.modes = k (2);
            snare.snappy = k (4);
            snare.low.set (k (6), 0.0f, sr);
            snare.drive.set (k (7));
            break;

        case DrumType::Clap:
            clap.band.set (k (0) * ratio, k (1), sr);
            clap.drive.set (k (5));
            break;

        case DrumType::Rim:
            rim.hz = k (0) * ratio;
            rim.ratio = k (1);
            rim.high.set (k (4), 0.1f, sr);
            rim.drive.set (k (5));
            break;

        case DrumType::Hat:
            hat.metal.tune (k (0) * ratio, k (5), sr);
            hat.band.set (k (2), 0.35f, sr);
            hat.high.set (k (3), 0.1f, sr);
            hat.noise = k (4);
            break;

        case DrumType::Cymbal:
            cymbal.metal.tune (k (0) * ratio, k (6), sr);
            cymbal.balance = k (3);
            cymbal.low.set (k (4) * 0.5f, 0.3f, sr);
            cymbal.high.set (k (4), 0.1f, sr);
            cymbal.noise = k (5);
            break;

        case DrumType::Tom:
            tom.hz = k (0) * ratio;
            tom.skin = k (4);
            tom.skinBand.set (k (5), 0.3f, sr);
            tom.drive.set (k (6));
            break;

        case DrumType::Cowbell:
        {
            const float hz = k (0) * ratio;
            cowbell.dtA = std::min (hz, maxHz()) / sr;
            cowbell.dtB = std::min (hz * k (1), maxHz()) / sr;
            cowbell.band.set (k (4), k (5), sr);
            break;
        }
    }
}

void DrumVoice::render (float* out, int numSamples, float gain, float gainStep) noexcept
{
    const int n = std::min (numSamples, samplesLeft);
    if (n <= 0)
        return;
    samplesLeft -= n;

    const float top = maxHz();
    float g = gain * outputGain;
    const float step = gainStep * outputGain;

    switch (drumType)
    {
        case DrumType::Kick:
        {
            auto& s = kick;
            for (int i = 0; i < n; ++i, g += step)
            {
                const float hz = std::min (s.hz * semitoneRatio (s.sweepSemis * s.sweep.next()), top);
                float env = 1.0f;
                if (s.holdLeft > 0)
                    --s.holdLeft;
                else
                    env = s.amp.next();
                const float x = advance (s.phase, hz, sr) * env + noise.next() * s.clickAmount * s.click.next();
                s.lp += s.lpCoef * (s.drive (x) - s.lp);
                out[i] += s.lp * g;
            }
            break;
        }

        case DrumType::Snare:
        {
            auto& s = snare;
            const float lowWeight = 1.0f - 0.6f * s.modes;
            for (int i = 0; i < n; ++i, g += step)
            {
                const float hz = std::min (s.hz * semitoneRatio (s.bendSemis * s.bend.next()), top);
                const float tone = advance (s.a, hz, sr) * lowWeight * s.toneA.next()
                                   + advance (s.b, std::min (hz * 1.59f, top), sr) * s.modes * s.toneB.next();
                s.high.process (noise.next());
                s.low.process (s.high.hp);
                out[i] += s.drive (tone + s.low.lp * s.snappy * 1.5f * s.noise.next()) * g;
            }
            break;
        }

        case DrumType::Clap:
        {
            auto& s = clap;
            for (int i = 0; i < n; ++i, g += step)
            {
                if (s.burst + 1 < s.numBursts && s.t >= s.starts[(size_t) s.burst + 1])
                {
                    ++s.burst;
                    s.env.value = 1.0f;
                    s.env.coef = s.burst + 1 < s.numBursts ? s.burstCoef : s.tailCoef;
                }
                ++s.t;
                s.band.process (noise.next() * s.env.next());
                out[i] += s.drive (s.band.bp) * g;
            }
            break;
        }

        case DrumType::Rim:
        {
            auto& s = rim;
            const float hzA = std::min (s.hz, top);
            const float hzB = std::min (s.hz * s.ratio, top);
            for (int i = 0; i < n; ++i, g += step)
            {
                const float x = advance (s.a, hzA, sr) * s.modeA.next() + 0.7f * advance (s.b, hzB, sr) * s.modeB.next()
                                + noise.next() * s.clickAmount * s.click.next();
                s.high.process (x);
                out[i] += s.drive (s.high.hp) * g;
            }
            break;
        }

        case DrumType::Hat:
        {
            auto& s = hat;
            for (int i = 0; i < n; ++i, g += step)
            {
                s.band.process (s.metal.next() * (1.0f - s.noise) + noise.next() * s.noise);
                s.high.process (s.band.bp);
                out[i] += s.high.hp * s.env.next() * g;
            }
            break;
        }

        case DrumType::Cymbal:
        {
            auto& s = cymbal;
            for (int i = 0; i < n; ++i, g += step)
            {
                const float x = s.metal.next() * (1.0f - s.noise) + noise.next() * s.noise;
                s.low.process (x);
                s.high.process (x);
                out[i] += (s.low.bp * s.body.next() * (1.0f - s.balance) + s.high.hp * s.shimmer.next() * s.balance) * g;
            }
            break;
        }

        case DrumType::Tom:
        {
            auto& s = tom;
            for (int i = 0; i < n; ++i, g += step)
            {
                const float hz = std::min (s.hz * semitoneRatio (s.bendSemis * s.bend.next()), top);
                s.skinBand.process (noise.next());
                const float x = advance (s.a, hz, sr) * s.env.next()
                                + 0.25f * advance (s.b, std::min (hz * 1.5f, top), sr) * s.overtone.next()
                                + s.skinBand.bp * s.skin * s.skinEnv.next();
                out[i] += s.drive (x) * g;
            }
            break;
        }

        case DrumType::Cowbell:
        {
            auto& s = cowbell;
            const float bodyWeight = 1.0f - 0.7f * s.snap;
            for (int i = 0; i < n; ++i, g += step)
            {
                s.band.process ((s.a.next (s.dtA) + s.b.next (s.dtB)) * 0.5f);
                out[i] += s.band.bp * (s.snap * s.snapEnv.next() + bodyWeight * s.env.next()) * g;
            }
            break;
        }
    }
}

std::vector<float> renderPreview (DrumType type, const Knobs& knobs, float sampleRate, float maxSeconds, uint32_t seed)
{
    DrumVoice voice;
    voice.start (type, knobs, 1.0f, sampleRate, seed);

    const auto maxSamples = (size_t) std::max (1.0f, maxSeconds * sampleRate);
    std::vector<float> out;
    out.reserve (std::min<size_t> (maxSamples, 1u << 18));

    std::array<float, DrumVoice::controlInterval> chunk {};
    while (voice.active() && out.size() < maxSamples)
    {
        chunk.fill (0.0f);
        voice.render (chunk.data(), (int) chunk.size(), 1.0f, 0.0f);
        out.insert (out.end(), chunk.begin(), chunk.end());
    }
    out.resize (std::min (out.size(), maxSamples));
    return out;
}

} // namespace loom::drumsynth
