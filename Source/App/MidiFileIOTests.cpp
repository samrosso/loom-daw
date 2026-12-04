#include "MidiFileIO.h"

namespace loom
{

namespace
{
    struct TempDirectory
    {
        juce::File dir { juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LoomMidiFileIOTest_" + juce::String (juce::Random::getSystemRandom().nextInt64())) };

        TempDirectory() { dir.createDirectory(); }
        ~TempDirectory() { dir.deleteRecursively(); }
    };

    // Raw channel events as `(tick, status)`, never reordered.
    std::vector<std::pair<int, int>> rawChannelEvents (const juce::File& file)
    {
        juce::MemoryBlock block;
        std::vector<std::pair<int, int>> out;
        if (! file.loadFileAsData (block) || block.getSize() < 22)
            return out;

        const auto* d = static_cast<const juce::uint8*> (block.getData());
        const size_t size = block.getSize();
        size_t i = 22;   // MThd chunk is 14 bytes, then "MTrk" and length.
        int tick = 0;
        int status = 0;
        const auto vlq = [&]
        {
            int v = 0;
            while (i < size)
            {
                const auto b = d[i++];
                v = (v << 7) | (b & 0x7f);
                if ((b & 0x80) == 0)
                    break;
            }
            return v;
        };

        while (i < size)
        {
            tick += vlq();
            if (i >= size)
                break;
            if ((d[i] & 0x80) != 0)
                status = d[i++];
            if (status == 0xff)
            {
                ++i;            // meta type.
                i += (size_t) vlq();
                continue;
            }
            const int type = status & 0xf0;
            out.push_back ({ tick, status });
            i += (type == 0xc0 || type == 0xd0) ? 1 : 2;
        }
        return out;
    }
}

/** MIDI file round trip, backing PianoRoll Import/Export. */
class MidiFileIOTests final : public juce::UnitTest
{
public:
    MidiFileIOTests() : juce::UnitTest ("MidiFileIO", "Loom") {}

    void runTest() override
    {
        beginTest ("writePatternToMidiFile then readPatternFromMidiFile round-trips pitch/timing/velocity");
        {
            TempDirectory temp;
            const auto file = temp.dir.getChildFile ("pattern.mid");

            std::vector<MidiNoteDescriptor> written;
            written.push_back ({ 60, 0.0, 1.0, 1.0f });
            written.push_back ({ 64, 1.0, 0.5, 0.5f });
            written.push_back ({ 67, 1.5, 2.0, 0.25f });

            expect (writePatternToMidiFile (file, written, 4.0));
            expect (file.existsAsFile());

            std::vector<MidiNoteDescriptor> read;
            double patternLengthBeats = 0.0;
            expect (readPatternFromMidiFile (file, read, patternLengthBeats));

            expectEquals ((int) read.size(), (int) written.size());
            for (size_t i = 0; i < written.size() && i < read.size(); ++i)
            {
                expectEquals (read[i].pitch, written[i].pitch);
                expectWithinAbsoluteError (read[i].startBeat, written[i].startBeat, 0.01);
                expectWithinAbsoluteError (read[i].lengthBeats, written[i].lengthBeats, 0.01);
                // Velocity round-trips only to 1/127.
                expectWithinAbsoluteError ((double) read[i].velocity, (double) written[i].velocity, 0.01);
            }
            // Last note ends at 3.5. Pattern's 4 beats win.
            expectWithinAbsoluteError (patternLengthBeats, 4.0, 0.01);
        }

        beginTest ("a note past the pattern end sets the length, never cut short");
        {
            TempDirectory temp;
            const auto file = temp.dir.getChildFile ("overhang.mid");

            expect (writePatternToMidiFile (file, { { 60, 3.0, 2.0, 1.0f } }, 4.0));

            std::vector<MidiNoteDescriptor> read;
            double patternLengthBeats = 0.0;
            expect (readPatternFromMidiFile (file, read, patternLengthBeats));
            expectEquals ((int) read.size(), 1);
            expectWithinAbsoluteError (patternLengthBeats, 5.0, 0.01);
        }

        beginTest ("a repeated pitch played back to back stays two notes, note-off first in the file");
        {
            TempDirectory temp;
            const auto file = temp.dir.getChildFile ("repeat.mid");

            // Listed second-note-first, which once broke ordering.
            std::vector<MidiNoteDescriptor> written;
            written.push_back ({ 60, 1.0, 1.0, 1.0f });
            written.push_back ({ 60, 0.0, 1.0, 1.0f });
            expect (writePatternToMidiFile (file, written, 2.0));

            // Check raw bytes: juce::MidiFile reorders on read.
            // At tick 960 the note-off comes first.
            const auto events = rawChannelEvents (file);
            int firstAt960 = -1;
            for (const auto& [tick, status] : events)
                if (tick == 960)
                {
                    firstAt960 = status & 0xf0;
                    break;
                }
            expectEquals (firstAt960, 0x80);

            std::vector<MidiNoteDescriptor> read;
            double patternLengthBeats = 0.0;
            expect (readPatternFromMidiFile (file, read, patternLengthBeats));
            expectEquals ((int) read.size(), 2);
            for (const auto& n : read)
                expectWithinAbsoluteError (n.lengthBeats, 1.0, 0.01);
        }

    }
};

static MidiFileIOTests midiFileIOTests;

} // namespace loom
