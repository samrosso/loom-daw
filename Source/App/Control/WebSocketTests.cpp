#include "WebSocket.h"

namespace loom
{

class WebSocketTests final : public juce::UnitTest
{
public:
    WebSocketTests() : juce::UnitTest ("WebSocket", "Loom") {}

    void runTest() override
    {
        beginTest ("accept key matches RFC 6455 section 1.3");
        expectEquals (ws::acceptKey ("dGhlIHNhbXBsZSBub25jZQ=="), juce::String ("s3pPLMBiTxaQ9kYGzzhZRbK+xOo="));

        beginTest ("a masked client frame decodes, a partial one waits");
        {
            const uint8_t mask[4] = { 0x37, 0xFA, 0x21, 0x3D };
            juce::MemoryBlock frame;
            const uint8_t head[2] = { 0x81, 0x85 };
            frame.append (head, 2);
            frame.append (mask, 4);
            const char* hello = "Hello";
            for (int i = 0; i < 5; ++i)
            {
                const auto b = static_cast<uint8_t> (hello[i] ^ mask[i % 4]);
                frame.append (&b, 1);
            }

            ws::Frame out;
            expectEquals (ws::decodeFrame (frame.getData(), frame.getSize() - 1, 1024, out), (int64_t) 0);
            expectEquals (ws::decodeFrame (frame.getData(), frame.getSize(), 1024, out), (int64_t) frame.getSize());
            expectEquals (out.opcode, (int) ws::text);
            expectEquals (out.payload.toString(), juce::String ("Hello"));
        }

        beginTest ("unmasked client frames and oversize payloads are refused");
        {
            const uint8_t unmasked[7] = { 0x81, 0x05, 'H', 'e', 'l', 'l', 'o' };
            ws::Frame out;
            expectEquals (ws::decodeFrame (unmasked, sizeof (unmasked), 1024, out), (int64_t) -1);

            const uint8_t big[8] = { 0x81, 0xFE, 0x10, 0x00, 0, 0, 0, 0 };
            expectEquals (ws::decodeFrame (big, sizeof (big), 1024, out), (int64_t) -1);
        }

        beginTest ("handshake parses token and upgrade headers");
        {
            ws::HandshakeRequest request;
            expect (ws::parseHandshake ("GET /?token=abc%20d HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\n"
                                        "Connection: keep-alive, Upgrade\r\nSec-WebSocket-Key: k==\r\n", request));
            expect (request.isUpgrade);
            expectEquals (request.query["token"], juce::String ("abc d"));
            expect (request.origin.isEmpty());
        }
    }
};

static WebSocketTests webSocketTests;

} // namespace loom
