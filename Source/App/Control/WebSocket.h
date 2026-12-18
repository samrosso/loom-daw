#pragma once

#include <juce_core/juce_core.h>

/*  The minimal RFC 6455 server side the Control API needs.
    Text frames, ping and close. No extensions, no fragment output. */

namespace loom::ws
{

enum Opcode
{
    continuation = 0x0,
    text = 0x1,
    binary = 0x2,
    close = 0x8,
    ping = 0x9,
    pong = 0xA
};

struct Frame
{
    int opcode = 0;
    bool fin = true;
    juce::MemoryBlock payload;
};

[[nodiscard]] juce::MemoryBlock sha1 (const void* data, size_t size);

// Sec-WebSocket-Accept for a client's Sec-WebSocket-Key.
[[nodiscard]] juce::String acceptKey (const juce::String& clientKey);

// Server frames are never masked.
[[nodiscard]] juce::MemoryBlock encodeFrame (int opcode, const void* data, size_t size);

// Decodes one frame from `bytes`. Returns bytes used, 0 if incomplete, -1 on error.
[[nodiscard]] int64_t decodeFrame (const void* bytes, size_t size, size_t maxPayload, Frame& out);

struct HandshakeRequest
{
    juce::String path;
    juce::StringPairArray query;
    juce::String key;
    juce::String origin;
    bool isUpgrade = false;
};

// Parses the HTTP head, up to the blank line. False if malformed.
[[nodiscard]] bool parseHandshake (const juce::String& head, HandshakeRequest& out);

} // namespace loom::ws
