#include "WebAssetProvider.h"
#include "WoffDecoder.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstring>

namespace loom
{

class WoffDecoderTests final : public juce::UnitTest
{
public:
    WoffDecoderTests() : juce::UnitTest ("WoffDecoder", "Loom") {}

    void runTest() override
    {
        const WebAssetProvider assets;

        for (const auto* prefix : { "dm-sans-latin-400-normal-", "dm-sans-latin-600-normal-",
                                    "jetbrains-mono-latin-400-normal-" })
        {
            beginTest (juce::String ("decodes ") + prefix + "woff into a loadable typeface");
            const auto woffFile = assets.findAsset (prefix, ".woff");
            expect (woffFile.has_value(), "missing from ui/dist");

            if (! woffFile.has_value())
                continue;

            const auto sfnt = woff::toSfnt (woffFile->data.data(), woffFile->data.size());
            expect (sfnt.getSize() > 1000);

            const auto* bytes = static_cast<const uint8_t*> (sfnt.getData());
            expect (sfnt.getSize() >= 4 && bytes[0] == 0 && bytes[1] == 1 && bytes[2] == 0 && bytes[3] == 0,
                    "not a TrueType sfnt");

            const auto typeface = juce::Typeface::createSystemTypefaceFor (sfnt.getData(), sfnt.getSize());
            expect (typeface != nullptr);
        }

        beginTest ("rejects input that is not WOFF 1.0");
        const char notWoff[64] = "wOF2 this is not a woff1 font at all";
        expect (woff::toSfnt (notWoff, sizeof (notWoff)).isEmpty());
        expect (woff::toSfnt (nullptr, 0).isEmpty());

        beginTest ("rejects a table that runs past the end of the file");
        uint8_t truncated[64] {};
        const uint8_t header[] = { 'w', 'O', 'F', 'F', 0, 1, 0, 0, 0, 0, 0, 64, 0, 1 };
        std::memcpy (truncated, header, sizeof (header));
        const uint8_t entry[] = { 'h', 'e', 'a', 'd', 0, 0, 0, 44, 0, 0, 1, 0, 0, 0, 1, 0 };
        std::memcpy (truncated + 44, entry, sizeof (entry));
        expect (woff::toSfnt (truncated, sizeof (truncated)).isEmpty());
    }
};

static WoffDecoderTests woffDecoderTests;

} // namespace loom
