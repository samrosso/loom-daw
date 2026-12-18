#include "ChordEngine.h"
#include "ScaleFitProcessor.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace loom::chord
{

namespace
{
    constexpr int floorDiv (int a, int b) noexcept
    {
        const int q = a / b;
        return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
    }

    constexpr int wrap (int a, int m) noexcept { return ((a % m) + m) % m; }

    double wrapBeats (double a, double m) noexcept
    {
        const double r = std::fmod (a, m);
        return r < 0.0 ? r + m : r;
    }

    void addMask (Notes& out, int mask) noexcept
    {
        for (int bit = 0; bit < learnBits; ++bit)
            if ((mask >> bit) & 1)
                out.add (bit);
    }

    void addShape (Notes& out, int shape) noexcept
    {
        const auto& sh = shapes[(size_t) std::clamp (shape, 0, numShapes - 1)];
        for (int i = 0; i < sh.count; ++i)
            out.add (sh.intervals[(size_t) i]);
    }

    Notes stackFrom (const Key& key, int degree, const Settings& s) noexcept
    {
        Notes out;
        const auto& st = stacks[(size_t) std::clamp (s.stack, 0, numStacks - 1)];
        const int count = std::clamp (s.size, 0, numSizes - 1) + 3;
        const int base = degreeOffset (key, degree);
        for (int k = 0; k < count; ++k)
            out.add (degreeOffset (key, degree + st[(size_t) k]) - base);
        out.sortUnique();
        return out;
    }

    // Skips octaves already taken. Doublings keep every voice.
    void moveOctave (Notes& a, int i, int direction) noexcept
    {
        int& x = a.v[(size_t) i];
        do
            x += 12 * direction;
        while (std::count (a.begin(), a.end(), x) > 1);
    }

    void invert (Notes& a, int k) noexcept
    {
        a.sortUnique();
        if (a.size == 0)
            return;
        for (int i = 0; i < k; ++i)
        {
            moveOctave (a, 0, 1);
            std::sort (a.v.begin(), a.v.begin() + a.size);
        }
        for (int i = 0; i > k; --i)
        {
            moveOctave (a, a.size - 1, -1);
            std::sort (a.v.begin(), a.v.begin() + a.size);
        }
    }

    // Drops count from the top note, as on a guitar.
    void spread (Notes& a, Voicing voicing) noexcept
    {
        a.sortUnique();
        const int n = a.size;
        const auto drop = [&a] (int i) { moveOctave (a, i, -1); };
        switch (voicing)
        {
            case Voicing::Drop2:  if (n >= 3) drop (n - 2); break;
            case Voicing::Drop3:  if (n >= 4) drop (n - 3); break;
            case Voicing::Drop24: if (n >= 4) { drop (n - 2); drop (n - 4); } break;
            case Voicing::Open:   if (n >= 3) for (int i = 1; i < n - 1; i += 2) moveOctave (a, i, 1); break;
            case Voicing::Close:  break;
        }
        std::sort (a.v.begin(), a.v.begin() + a.size);
    }

    int nearestCost (const Notes& from, const Notes& to) noexcept
    {
        int sum = 0;
        for (const int x : from)
        {
            int best = std::numeric_limits<int>::max();
            for (const int y : to)
                best = std::min (best, std::abs (x - y));
            sum += best;
        }
        return sum;
    }

    // Unequal sizes count both ways, so dropped voices cost too.
    double moveCost (const Notes& a, const Notes& b) noexcept
    {
        if (a.size != b.size)
            return 0.5 * (nearestCost (a, b) + nearestCost (b, a));

        int sum = 0;
        for (int i = 0; i < a.size; ++i)
            sum += std::abs (a.v[(size_t) i] - b.v[(size_t) i]);
        return sum;
    }

    // DESIGN NOTE: every inversion at every octave.
    // Least motion wins; Center bounds the drift.
    // Inversion only breaks ties and seeds the first chord.
    Notes smoothVoice (const Notes& tones, int root, const Notes& previous,
                       Voicing voicing, int center, int inversion) noexcept
    {
        Notes best;
        double bestCost = std::numeric_limits<double>::max();
        const int n = tones.size;
        for (int j = -(n - 1); j <= n - 1; ++j)
        {
            Notes shaped = tones;
            invert (shaped, j);
            spread (shaped, voicing);
            for (int o = -3; o <= 3; ++o)
            {
                Notes candidate;
                double sum = 0.0;
                for (const int x : shaped)
                {
                    candidate.add (root + x + 12 * o);
                    sum += root + x + 12 * o;
                }
                if (candidate.size == 0 || candidate.v[0] < 0 || candidate.v[(size_t) candidate.size - 1] > 127)
                    continue;

                const double mean = sum / candidate.size;
                const double cost = (previous.size > 0 ? moveCost (candidate, previous) : 0)
                                  + 2.0 * std::max (0.0, std::abs (mean - center) - 6.0)
                                  + 0.05 * std::abs (j - inversion) + 0.01 * std::abs (o);
                if (cost < bestCost)
                {
                    bestCost = cost;
                    best = candidate;
                }
            }
        }

        if (best.size > 0)
            return best;

        Notes fallback = tones;
        invert (fallback, inversion);
        spread (fallback, voicing);
        for (int i = 0; i < fallback.size; ++i)
            fallback.v[(size_t) i] += root;
        return fallback;
    }

    // DESIGN NOTE: flats borrow from parallel minor, then Phrygian.
    // So bVI and bIII get maj7, and bII is Neapolitan.
    // Sharps are passing diminished chords in 3rds.
    // Other stacks plane the unaltered degree's chord.
    // A root landing on a key tone takes its chord.
    Notes alteredStack (const Key& key, int degree, int root, int alter, const Settings& s) noexcept
    {
        const int rel = wrap (root - key.root, 12);
        for (int i = 0; i < key.count; ++i)
            if (key.tones[(size_t) i] == rel)
                return stackFrom (key, i, s);

        const int size = std::clamp (s.size, 0, numSizes - 1);
        Notes out;
        if (alter > 0)
        {
            if (s.stack != 0)
                return stackFrom (key, degree, s);
            addShape (out, alteredSharpShape[(size_t) size]);
            return out;
        }

        for (const int scale : borrowedScales)
        {
            const auto borrowed = makeKey (key.root, scale);
            for (int i = 0; i < borrowed.count; ++i)
                if (borrowed.tones[(size_t) i] == rel)
                    return stackFrom (borrowed, i, s);
        }
        addShape (out, alteredMajorShape[(size_t) size]);
        return out;
    }

    struct Base
    {
        int root = 0;
        Notes intervals;
        bool rest = false;
    };

    Base chordBase (int pitch, const Settings& s, const Key& key, int slot) noexcept
    {
        Base b;
        if (slot >= 0)
        {
            const auto& sl = s.slots[(size_t) slot];
            int degree = 0;
            if (s.advance == Advance::Keys || ! s.anchorInput)
            {
                degree = sl.degree - 1 + s.shift;
                const int tonicRoot = key.root + degreeOffset (key, degree) + sl.alter;
                int root = tonicRoot + 12 * (int) std::floor ((pitch - tonicRoot) / 12.0 + 0.5);
                if (root - pitch > 5) root -= 12;
                if (pitch - root > 6) root += 12;
                b.root = root;
            }
            else
            {
                const auto snapped = snapToKey (pitch, key);
                degree = snapped.degree + sl.degree - 1 + s.shift;
                b.root = snapped.tonic + degreeOffset (key, degree) + sl.alter;
            }

            if (sl.chord == slotChordRest)
            {
                b.rest = true;
                return b;
            }
            if (sl.chord == slotChordLearned)
                addMask (b.intervals, sl.mask);
            else if (sl.chord != slotChordAuto)
                addShape (b.intervals, sl.chord - 1);
            else if (s.mode == Mode::Shape)
                addShape (b.intervals, s.shape);
            else if (s.mode == Mode::Learn)
                addMask (b.intervals, s.learnMask);
            else if (sl.alter != 0)
                b.intervals = alteredStack (key, degree, b.root, sl.alter, s);
            else
                b.intervals = stackFrom (key, degree, s);
        }
        else if (s.mode == Mode::Shape)
        {
            b.root = pitch;
            addShape (b.intervals, s.shape);
        }
        else if (s.mode == Mode::Scale)
        {
            const auto snapped = snapToKey (pitch, key);
            const int degree = snapped.degree + s.shift;
            b.root = snapped.tonic + degreeOffset (key, degree);
            b.intervals = stackFrom (key, degree, s);
        }
        else
        {
            b.root = pitch;
            addMask (b.intervals, s.learnMask);
        }

        if (b.intervals.size == 0)
            b.intervals.add (0);
        b.intervals.sortUnique();
        return b;
    }
}

void Notes::sortUnique() noexcept
{
    std::sort (v.begin(), v.begin() + size);
    size = (int) (std::unique (v.begin(), v.begin() + size) - v.begin());
}

bool Notes::contains (int pitch) const noexcept
{
    return std::find (begin(), end(), pitch) != end();
}

bool Notes::operator== (const Notes& other) const noexcept
{
    return size == other.size && std::equal (begin(), end(), other.begin());
}

Settings audible (const Settings& s) noexcept
{
    const Settings d;
    Settings out = s;
    if (s.mode != Mode::Shape)
        out.shape = d.shape;
    if (s.mode != Mode::Learn)
        out.learnMask = d.learnMask;
    if (s.mode != Mode::Scale)
    {
        out.size = d.size;
        out.stack = d.stack;
    }
    if (! s.smooth)
        out.reg = d.reg;
    if (! s.smooth || s.reg != Register::Fixed)
        out.center = d.center;
    if (! s.smooth || s.reg != Register::Input)
        out.offset = d.offset;
    if (! s.prog)
    {
        out.length = d.length;
        out.step = d.step;
        out.advance = d.advance;
        out.anchorInput = d.anchorInput;
        out.slots = d.slots;
        if (s.mode != Mode::Scale)
        {
            out.root = d.root;
            out.scale = d.scale;
            out.shift = d.shift;
        }
        return out;
    }

    if (s.advance == Advance::Keys)
        out.anchorInput = d.anchorInput;
    for (int i = 0; i < numSlots; ++i)
    {
        auto& slot = out.slots[(size_t) i];
        if (i >= std::clamp (s.length, 1, numSlots))
            slot = Slot {};
        if (slot.chord != slotChordLearned)
            slot.mask = Slot {}.mask;
        if (s.advance != Advance::Clock)
            slot.halves = Slot {}.halves;
    }
    return out;
}

int registerCenter (const Settings& s, int pitch) noexcept
{
    if (s.reg == Register::Fixed)
        return s.center;
    return std::clamp (pitch + s.offset, 0, 127);
}

Key makeKey (int root, int chordScale) noexcept
{
    Key key;
    key.root = wrap (root, 12);
    const auto scale = static_cast<ScaleFitProcessor::Scale> (toScaleFitScale (std::clamp (chordScale, 0, numChordScales - 1)));
    const int mask = ScaleFitProcessor::scaleMask (scale);
    for (int i = 0; i < 12; ++i)
        if ((mask >> i) & 1)
            key.tones[(size_t) key.count++] = i;
    if (key.count == 0)
        key.tones[(size_t) key.count++] = 0;
    return key;
}

int degreeOffset (const Key& key, int j) noexcept
{
    return 12 * floorDiv (j, key.count) + key.tones[(size_t) wrap (j, key.count)];
}

Snapped snapToKey (int pitch, const Key& key) noexcept
{
    const int base = floorDiv (pitch - key.root, 12) * 12 + key.root;
    int best = pitch;
    int bestDistance = std::numeric_limits<int>::max();
    for (int o = -1; o <= 1; ++o)
        for (int i = 0; i < key.count; ++i)
        {
            const int c = base + o * 12 + key.tones[(size_t) i];
            const int d = std::abs (c - pitch);
            if (d < bestDistance || (d == bestDistance && c < best))
            {
                best = c;
                bestDistance = d;
            }
        }

    Snapped out;
    out.pitch = best;
    const int rel = wrap (best - key.root, 12);
    for (int i = 0; i < key.count; ++i)
        if (key.tones[(size_t) i] == rel)
            out.degree = i;
    out.tonic = best - rel;
    return out;
}

ClockPosition clockPosition (const Settings& s, double beats) noexcept
{
    const int length = std::clamp (s.length, 1, numSlots);
    double total = 0.0;
    for (int i = 0; i < length; ++i)
        total += s.slots[(size_t) i].beats();

    double x = wrapBeats (beats, total);
    for (int k = 0; k < length; ++k)
    {
        const int j = wrap (s.step - 1 + k, length);
        const double b = s.slots[(size_t) j].beats();
        if (x < b)
            return { j, b > 0.0 ? x / b : 0.0 };
        x -= b;
    }
    return { wrap (s.step - 1, length), 0.0 };
}

int clockSlot (const Settings& s, double beats) noexcept
{
    return clockPosition (s, beats).slot;
}

double nextClockBoundary (const Settings& s, double beats) noexcept
{
    const int length = std::clamp (s.length, 1, numSlots);
    double total = 0.0;
    for (int i = 0; i < length; ++i)
        total += s.slots[(size_t) i].beats();

    const double cycleStart = beats - wrapBeats (beats, total);
    double edge = cycleStart;
    for (int k = 0; k <= length; ++k)
    {
        edge += s.slots[(size_t) wrap (s.step - 1 + k, length)].beats();
        if (edge > beats + 1.0e-9)
            return edge;
    }
    return cycleStart + total;
}

int slotIndex (const Settings& s, const Key& key, int pitch, const SlotContext& context) noexcept
{
    if (! s.prog)
        return -1;

    const int length = std::clamp (s.length, 1, numSlots);
    int advance = 0;
    switch (s.advance)
    {
        case Advance::Note:  advance = context.noteIndex; break;
        case Advance::Clock: return clockSlot (s, context.beats);
        case Advance::Keys:  advance = snapToKey (pitch, key).degree; break;
        case Advance::Step:  break;
    }
    return wrap (s.step - 1 + advance, length);
}

Chord buildChord (int pitch, const Settings& settings, const Key& key, int slot,
                  int center, const Notes& previous) noexcept
{
    Chord out;
    const auto base = chordBase (pitch, settings, key, slot);
    out.root = base.root;
    if (base.rest)
    {
        out.rest = true;
        return out;
    }

    const int inversion = std::clamp (settings.inversion + (slot >= 0 ? settings.slots[(size_t) slot].inversion : 0),
                                      -maxInversion, maxInversion);

    Notes tones = base.intervals;
    if (settings.omit == 1 && tones.size > 2 && tones.contains (0))
    {
        Notes kept;
        for (const int x : tones)
            if (x != 0)
                kept.add (x);
        tones = kept;
    }
    else if (settings.omit == 2 && tones.size > 2)
    {
        for (int i = 0; i < tones.size; ++i)
            if (wrap (tones.v[(size_t) i], 12) == 7)
            {
                std::copy (tones.v.begin() + i + 1, tones.v.begin() + tones.size, tones.v.begin() + i);
                --tones.size;
                break;
            }
    }

    Notes voiced;
    if (settings.smooth)
    {
        // The added Bass is not a voice to lead from.
        Notes upper = previous;
        if (settings.bass > 0 && upper.size > 1)
        {
            std::copy (upper.v.begin() + 1, upper.v.begin() + upper.size, upper.v.begin());
            --upper.size;
        }
        // Leading outweighs Center per voice, so lead from Center's octave.
        if (upper.size > 0)
        {
            double sum = 0.0;
            for (const int p : upper)
                sum += p;
            const double away = center - sum / upper.size;
            if (std::abs (away) > 7.0)
                for (int i = 0; i < upper.size; ++i)
                    upper.v[(size_t) i] += 12 * (int) std::lround (away / 12.0);
        }
        voiced = smoothVoice (tones, base.root, upper, settings.voicing, center, inversion);
    }
    else
    {
        voiced = tones;
        invert (voiced, inversion);
        spread (voiced, settings.voicing);
        for (int i = 0; i < voiced.size; ++i)
            voiced.v[(size_t) i] += base.root;
    }

    Notes all = voiced;
    if (settings.bass > 0 && voiced.size > 0)
    {
        int bass = voiced.v[0] - 1;
        while (wrap (bass, 12) != wrap (base.root, 12))
            --bass;
        all.add (bass - 12 * (settings.bass - 1));
    }

    all.sortUnique();
    Notes inRange;
    for (const int p : all)
        if (p >= 0 && p <= 127)
            inRange.add (p);

    // Over the cap, cut above the lowest. The top carries the melody.
    const int excess = inRange.size - maxOutputNotes;
    for (int i = 0; i < inRange.size; ++i)
        if (excess <= 0 || i == 0 || i > excess)
            out.pitches.add (inRange.v[(size_t) i]);
    return out;
}

int learnMask (const Notes& held) noexcept
{
    if (held.size == 0)
        return defaultLearnMask;
    Notes sorted = held;
    sorted.sortUnique();
    const int lowest = sorted.v[0];
    const int rootPitch = lowest - wrap (lowest - learnedRoot (sorted), 12);
    int mask = 0;
    for (const int p : sorted)
        if (p - rootPitch < learnBits)
            mask |= 1 << (p - rootPitch);
    return mask;
}

int learnedRoot (const Notes& sorted) noexcept
{
    if (sorted.size == 0)
        return 0;
    for (int c = 0; c < sorted.size; ++c)
    {
        const int candidate = wrap (sorted.v[(size_t) c], 12);
        int classes = 0;
        for (const int p : sorted)
            classes |= 1 << wrap (p - candidate, 12);
        for (const auto& shape : shapes)
        {
            int want = 0;
            for (int i = 0; i < shape.count; ++i)
                want |= 1 << wrap (shape.intervals[(size_t) i], 12);
            if (want == classes)
                return candidate;
        }
    }
    return wrap (sorted.v[0], 12);
}

Slot learnSlot (const Notes& held, const Key& key, int shift) noexcept
{
    Slot slot;
    slot.chord = slotChordLearned;
    slot.mask = learnMask (held);
    if (held.size == 0)
        return slot;

    Notes sorted = held;
    sorted.sortUnique();
    const int rootClass = learnedRoot (sorted);
    const int rel = wrap (rootClass - key.root, 12);
    int best = 0;
    int bestDelta = 99;
    for (int i = 0; i < key.count; ++i)
        for (const int octave : { 0, 12 })
        {
            const int d = rel - key.tones[(size_t) i] - octave;
            if (std::abs (d) < std::abs (bestDelta) || (std::abs (d) == std::abs (bestDelta) && d < bestDelta))
            {
                bestDelta = d;
                best = i;
            }
        }
    slot.degree = wrap (best - shift, key.count) + 1;
    slot.alter = std::clamp (bestDelta, -maxAlter, maxAlter);
    return slot;
}

} // namespace loom::chord
