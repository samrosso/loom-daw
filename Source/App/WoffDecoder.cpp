#include "WoffDecoder.h"

#include <cstring>
#include <vector>

namespace loom::woff
{

namespace
{
    constexpr uint32_t woffSignature   = 0x774F4646;   // "wOFF"
    constexpr size_t   woffHeaderSize  = 44;
    constexpr size_t   woffEntrySize   = 20;
    constexpr size_t   sfntHeaderSize  = 12;
    constexpr size_t   sfntRecordSize  = 16;

    uint32_t readU32 (const uint8_t* p) noexcept
    {
        return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | (uint32_t) p[3];
    }

    uint16_t readU16 (const uint8_t* p) noexcept
    {
        return (uint16_t) (((uint32_t) p[0] << 8) | (uint32_t) p[1]);
    }

    void writeU32 (uint8_t* p, uint32_t v) noexcept
    {
        p[0] = (uint8_t) (v >> 24); p[1] = (uint8_t) (v >> 16); p[2] = (uint8_t) (v >> 8); p[3] = (uint8_t) v;
    }

    void writeU16 (uint8_t* p, uint16_t v) noexcept
    {
        p[0] = (uint8_t) (v >> 8); p[1] = (uint8_t) v;
    }

    constexpr size_t padded (size_t n) noexcept { return (n + 3) & ~(size_t) 3; }

    struct Table
    {
        uint32_t tag, offset, compLength, origLength, checksum;
    };
}

juce::MemoryBlock toSfnt (const void* data, size_t size)
{
    const auto* in = static_cast<const uint8_t*> (data);

    if (in == nullptr || size < woffHeaderSize || readU32 (in) != woffSignature)
        return {};

    const auto flavor    = readU32 (in + 4);
    const auto numTables = readU16 (in + 12);

    if (numTables == 0 || woffHeaderSize + (size_t) numTables * woffEntrySize > size)
        return {};

    std::vector<Table> tables;
    tables.reserve (numTables);
    size_t sfntSize = sfntHeaderSize + (size_t) numTables * sfntRecordSize;

    for (size_t i = 0; i < numTables; ++i)
    {
        const auto* e = in + woffHeaderSize + i * woffEntrySize;
        const Table t { readU32 (e), readU32 (e + 4), readU32 (e + 8), readU32 (e + 12), readU32 (e + 16) };

        if ((size_t) t.offset + t.compLength > size || t.compLength > t.origLength)
            return {};

        sfntSize += padded (t.origLength);
        tables.push_back (t);
    }

    juce::MemoryBlock out (sfntSize, true);
    auto* o = static_cast<uint8_t*> (out.getData());

    uint16_t entrySelector = 0;
    while ((1u << (entrySelector + 1)) <= numTables)
        ++entrySelector;
    const auto searchRange = (uint16_t) ((1u << entrySelector) * 16);

    writeU32 (o, flavor);
    writeU16 (o + 4, numTables);
    writeU16 (o + 6, searchRange);
    writeU16 (o + 8, entrySelector);
    writeU16 (o + 10, (uint16_t) (numTables * 16 - searchRange));

    size_t dataOffset = sfntHeaderSize + (size_t) numTables * sfntRecordSize;

    for (size_t i = 0; i < tables.size(); ++i)
    {
        const auto& t = tables[i];
        auto* record = o + sfntHeaderSize + i * sfntRecordSize;
        writeU32 (record, t.tag);
        writeU32 (record + 4, t.checksum);
        writeU32 (record + 8, (uint32_t) dataOffset);
        writeU32 (record + 12, t.origLength);

        if (t.compLength == t.origLength)
        {
            std::memcpy (o + dataOffset, in + t.offset, t.origLength);
        }
        else
        {
            juce::GZIPDecompressorInputStream zlib (new juce::MemoryInputStream (in + t.offset, t.compLength, false),
                                                    true, juce::GZIPDecompressorInputStream::zlibFormat,
                                                    (juce::int64) t.origLength);

            if (zlib.read (o + dataOffset, (int) t.origLength) != (int) t.origLength)
                return {};
        }

        dataOffset += padded (t.origLength);
    }

    return out;
}

} // namespace loom::woff
