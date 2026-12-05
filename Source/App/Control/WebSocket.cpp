#include "WebSocket.h"

namespace loom::ws
{

namespace
{
uint32_t rotl (uint32_t v, int bits) { return (v << bits) | (v >> (32 - bits)); }
}

juce::MemoryBlock sha1 (const void* data, size_t size)
{
    uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };

    juce::MemoryBlock message (data, size);
    const uint64_t bitLength = static_cast<uint64_t> (size) * 8u;
    message.append ("\x80", 1);
    while (message.getSize() % 64 != 56)
        message.append ("\0", 1);
    for (int i = 7; i >= 0; --i)
    {
        const auto byte = static_cast<uint8_t> (bitLength >> (i * 8));
        message.append (&byte, 1);
    }

    const auto* bytes = static_cast<const uint8_t*> (message.getData());
    for (size_t chunk = 0; chunk < message.getSize(); chunk += 64)
    {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
        {
            const auto* p = bytes + chunk + static_cast<size_t> (i) * 4;
            w[i] = (uint32_t (p[0]) << 24) | (uint32_t (p[1]) << 16) | (uint32_t (p[2]) << 8) | uint32_t (p[3]);
        }
        for (int i = 16; i < 80; ++i)
            w[i] = rotl (w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i)
        {
            uint32_t f, k;
            if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else             { f = b ^ c ^ d;                   k = 0xCA62C1D6u; }

            const uint32_t t = rotl (a, 5) + f + e + k + w[i];
            e = d; d = c; c = rotl (b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }

    juce::MemoryBlock digest;
    for (auto word : h)
    {
        const uint8_t out[4] = { uint8_t (word >> 24), uint8_t (word >> 16), uint8_t (word >> 8), uint8_t (word) };
        digest.append (out, 4);
    }
    return digest;
}

juce::String acceptKey (const juce::String& clientKey)
{
    const auto joined = clientKey.trim() + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const auto utf8 = joined.toUTF8();
    const auto digest = sha1 (utf8.getAddress(), utf8.sizeInBytes() - 1);
    return juce::Base64::toBase64 (digest.getData(), digest.getSize());
}

juce::MemoryBlock encodeFrame (int opcode, const void* data, size_t size)
{
    juce::MemoryBlock frame;
    const uint8_t first = static_cast<uint8_t> (0x80 | (opcode & 0x0F));
    frame.append (&first, 1);

    if (size < 126)
    {
        const auto len = static_cast<uint8_t> (size);
        frame.append (&len, 1);
    }
    else if (size <= 0xFFFF)
    {
        const uint8_t len[3] = { 126, uint8_t (size >> 8), uint8_t (size) };
        frame.append (len, 3);
    }
    else
    {
        uint8_t len[9] = { 127 };
        for (int i = 0; i < 8; ++i)
            len[1 + i] = static_cast<uint8_t> (static_cast<uint64_t> (size) >> ((7 - i) * 8));
        frame.append (len, 9);
    }

    frame.append (data, size);
    return frame;
}

int64_t decodeFrame (const void* bytesIn, size_t size, size_t maxPayload, Frame& out)
{
    const auto* bytes = static_cast<const uint8_t*> (bytesIn);
    if (size < 2)
        return 0;

    const bool fin = (bytes[0] & 0x80) != 0;
    const int opcode = bytes[0] & 0x0F;
    const bool masked = (bytes[1] & 0x80) != 0;
    uint64_t length = bytes[1] & 0x7F;
    size_t pos = 2;

    // RFC 6455 5.1: clients must mask.
    if (! masked || (bytes[0] & 0x70) != 0)
        return -1;

    if (length == 126)
    {
        if (size < pos + 2)
            return 0;
        length = (uint64_t (bytes[2]) << 8) | bytes[3];
        pos += 2;
    }
    else if (length == 127)
    {
        if (size < pos + 8)
            return 0;
        length = 0;
        for (int i = 0; i < 8; ++i)
            length = (length << 8) | bytes[2 + i];
        pos += 8;
    }

    if (length > maxPayload)
        return -1;

    if (size < pos + 4 + length)
        return 0;

    const uint8_t* mask = bytes + pos;
    pos += 4;

    out.fin = fin;
    out.opcode = opcode;
    out.payload.setSize (static_cast<size_t> (length));
    auto* dest = static_cast<uint8_t*> (out.payload.getData());
    for (size_t i = 0; i < length; ++i)
        dest[i] = bytes[pos + i] ^ mask[i % 4];

    return static_cast<int64_t> (pos + length);
}

bool parseHandshake (const juce::String& head, HandshakeRequest& out)
{
    auto lines = juce::StringArray::fromLines (head);
    lines.removeEmptyStrings();
    if (lines.isEmpty())
        return false;

    const auto requestLine = juce::StringArray::fromTokens (lines[0], " ", "");
    if (requestLine.size() < 3 || requestLine[0] != "GET")
        return false;

    const auto target = requestLine[1];
    out.path = target.upToFirstOccurrenceOf ("?", false, false);
    for (const auto& pair : juce::StringArray::fromTokens (target.fromFirstOccurrenceOf ("?", false, false), "&", ""))
        if (pair.isNotEmpty())
            out.query.set (juce::URL::removeEscapeChars (pair.upToFirstOccurrenceOf ("=", false, false)),
                           juce::URL::removeEscapeChars (pair.fromFirstOccurrenceOf ("=", false, false)));

    bool upgradeHeader = false, connectionUpgrade = false;
    for (int i = 1; i < lines.size(); ++i)
    {
        const auto name = lines[i].upToFirstOccurrenceOf (":", false, false).trim().toLowerCase();
        const auto value = lines[i].fromFirstOccurrenceOf (":", false, false).trim();
        if (name == "sec-websocket-key")
            out.key = value;
        else if (name == "origin")
            out.origin = value;
        else if (name == "upgrade")
            upgradeHeader = value.equalsIgnoreCase ("websocket");
        else if (name == "connection")
            connectionUpgrade = value.containsIgnoreCase ("upgrade");
    }

    out.isUpgrade = upgradeHeader && connectionUpgrade && out.key.isNotEmpty();
    return true;
}

} // namespace loom::ws
