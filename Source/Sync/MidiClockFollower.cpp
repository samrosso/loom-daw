#include "MidiClockFollower.h"

#include <algorithm>
#include <cmath>

namespace loom
{

void MidiClockFollower::reset() noexcept
{
    *this = MidiClockFollower {};
}

void MidiClockFollower::handle (const MidiClockEvent& event) noexcept
{
    switch (event.type)
    {
        case MidiClockEvent::Type::pulse:
            addPulseTime (event.time);
            if (running)
            {
                if (awaitingFirstPulse)
                    awaitingFirstPulse = false;
                else
                    position += 1.0 / pulsesPerBeat;
                pulsedSinceStart = true;
            }
            break;

        case MidiClockEvent::Type::start:
            position = 0.0;
            [[fallthrough]];
        case MidiClockEvent::Type::resume:
            running = true;
            awaitingFirstPulse = true;
            pulsedSinceStart = false;
            startTime = event.time;
            break;

        case MidiClockEvent::Type::stop:
            if (running && pulsedSinceStart)
                position += 1.0 / pulsesPerBeat;
            running = false;
            awaitingFirstPulse = false;
            break;

        case MidiClockEvent::Type::songPosition:
            if (! running)
                position = std::max (0, event.songPosition16ths) / 4.0;
            break;
    }
}

void MidiClockFollower::addPulseTime (double time) noexcept
{
    // A gap this long is a new clock, not a slow one: restart the fit.
    if (lastPulseTime >= 0.0 && (time - lastPulseTime > timeoutSeconds || time < lastPulseTime))
        count = 0;

    lastPulseTime = time;
    times[(size_t) head] = time;
    head = (head + 1) % windowPulses;
    count = std::min (count + 1, windowPulses);
    refit();
}

void MidiClockFollower::refit() noexcept
{
    if (count < 2)
    {
        slope = 0.0;
        intercept = lastPulseTime;
        return;
    }

    // x = 0..count-1 oldest first, y = time relative to the oldest stamp so
    // the sums stay small. Closed-form mean and variance of x.
    const int oldest = (head - count + windowPulses) % windowPulses;
    const double origin = times[(size_t) oldest];
    const double n = (double) count;
    const double meanX = (n - 1.0) * 0.5;

    double sumY = 0.0;
    for (int i = 0; i < count; ++i)
        sumY += times[(size_t) ((oldest + i) % windowPulses)] - origin;
    const double meanY = sumY / n;

    double sxy = 0.0, sxx = 0.0;
    for (int i = 0; i < count; ++i)
    {
        const double dx = (double) i - meanX;
        sxy += dx * (times[(size_t) ((oldest + i) % windowPulses)] - origin - meanY);
        sxx += dx * dx;
    }

    slope = sxx > 0.0 ? sxy / sxx : 0.0;
    intercept = origin + meanY - slope * meanX;
}

bool MidiClockFollower::isReceiving (double now) const noexcept
{
    return lastPulseTime >= 0.0 && now - lastPulseTime <= timeoutSeconds;
}

double MidiClockFollower::getBpm() const noexcept
{
    return slope > 0.0 ? 60.0 / (slope * pulsesPerBeat) : 0.0;
}

double MidiClockFollower::firstPulseDueAt() const noexcept
{
    if (! running || ! awaitingFirstPulse || ! hasTempo())
        return -1.0;

    // The pulse grid the fit predicts, first point at or after the Start.
    const double last = fittedLastPulseTime();
    const double steps = std::ceil ((startTime - last) / slope - 1.0e-6);
    return last + slope * std::max (1.0, steps);
}

double MidiClockFollower::beatAt (double time) const noexcept
{
    if (! running || ! hasTempo())
        return position;

    const double beatsPerSecond = 1.0 / (slope * pulsesPerBeat);

    if (awaitingFirstPulse)
        return position + (time - firstPulseDueAt()) * beatsPerSecond;

    // No further than the timeout past the last pulse: a clock that went
    // quiet must not keep moving the master on its own.
    const double since = std::min (time - fittedLastPulseTime(), timeoutSeconds);
    return position + since * beatsPerSecond;
}

double SyncPll::wrapToQuantum (double beats, double quantum) noexcept
{
    if (quantum <= 0.0)
        return beats;

    double r = std::fmod (beats, quantum);
    if (r >= quantum * 0.5)
        r -= quantum;
    else if (r < -quantum * 0.5)
        r += quantum;
    return r;
}

SyncCorrection SyncPll::correct (double masterBpm, double masterBeat, double loomBeat, double quantum) noexcept
{
    SyncCorrection c;
    c.bpm = masterBpm;
    if (masterBpm <= 0.0)
        return c;

    const double error = wrapToQuantum (masterBeat - loomBeat, quantum);
    const double errorSeconds = error * 60.0 / masterBpm;

    if (std::abs (errorSeconds) > seekThresholdSeconds)
    {
        c.seek = true;
        c.seekBeat = std::max (0.0, loomBeat + error);
        return c;
    }

    if (std::abs (errorSeconds) < deadBandSeconds)
        return c;

    const double nudge = std::clamp (errorSeconds * gainPerSecond, -maxNudge, maxNudge);
    c.bpm = masterBpm * (1.0 + nudge);
    return c;
}

} // namespace loom
