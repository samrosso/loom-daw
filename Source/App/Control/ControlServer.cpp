#include "ControlServer.h"
#include "WebSocket.h"

#include <deque>

namespace loom
{

namespace
{
constexpr size_t maxHandshakeBytes = 8192;
constexpr size_t maxMessageBytes = 16 * 1024 * 1024;
constexpr int handshakeTimeoutMs = 5000;

void writeAll (juce::StreamingSocket& socket, const juce::String& text)
{
    const auto utf8 = text.toUTF8();
    socket.write (utf8.getAddress(), static_cast<int> (utf8.sizeInBytes() - 1));
}
} // namespace

class ControlServer::Connection final : public juce::Thread
{
public:
    Connection (ControlServer& ownerIn, int idIn, std::unique_ptr<juce::StreamingSocket> socketIn)
        : juce::Thread ("Loom Control Client"), id (idIn), owner (ownerIn), socket (std::move (socketIn)) {}

    ~Connection() override
    {
        close();
        writer.stopThread (2000);
        stopThread (2000);
    }

    // Unblocks reader and writer. Safe from any thread.
    // StreamingSocket::close is not: two callers double-close the handle.
    void close()
    {
        open = false;
        if (! socketClosed.exchange (true))
            socket->close();
        wake.signal();
    }

    // Queues a frame. Never blocks on the socket.
    // A client that stops reading is dropped, not waited on.
    void sendFrame (int opcode, const void* data, size_t size)
    {
        auto frame = ws::encodeFrame (opcode, data, size);
        bool overflow = false;
        {
            const juce::ScopedLock sl (outboxLock);
            if (! open)
                return;
            overflow = outboxBytes + frame.getSize() > maxOutboxBytes;
            if (! overflow)
            {
                outboxBytes += frame.getSize();
                outbox.push_back (std::move (frame));
            }
        }

        if (overflow)
            close();
        else
            wake.signal();
    }

    [[nodiscard]] bool isOpen() const noexcept { return open.load(); }
    [[nodiscard]] bool isFinished() const noexcept { return finished.load(); }

    const int id;

private:
    static constexpr size_t maxOutboxBytes = 64 * 1024 * 1024;

    class Writer final : public juce::Thread
    {
    public:
        explicit Writer (Connection& c) : juce::Thread ("Loom Control Writer"), connection (c) {}

        void run() override
        {
            while (! threadShouldExit() && connection.open)
            {
                connection.wake.wait (200);
                for (;;)
                {
                    juce::MemoryBlock frame;
                    {
                        const juce::ScopedLock sl (connection.outboxLock);
                        if (connection.outbox.empty())
                            break;
                        frame = std::move (connection.outbox.front());
                        connection.outbox.pop_front();
                    }
                    // One send may be partial.
                    const auto* data = static_cast<const char*> (frame.getData());
                    int remaining = static_cast<int> (frame.getSize());
                    while (remaining > 0)
                    {
                        const int sent = connection.socket->write (data, remaining);
                        if (sent <= 0)
                        {
                            connection.close();
                            return;
                        }
                        data += sent;
                        remaining -= sent;
                    }
                    const juce::ScopedLock sl (connection.outboxLock);
                    connection.outboxBytes -= frame.getSize();
                }
            }
        }

    private:
        Connection& connection;
    };

    void run() override
    {
        if (handshake())
        {
            writer.startThread();
            readLoop();
            close();
            owner.callbacks.onClosed (id);
        }

        close();
        finished = true;
    }

    // Lets the close reply go out before the socket shuts.
    void waitForEmptyOutbox (int timeoutMs)
    {
        const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32> (timeoutMs);
        while (open && juce::Time::getMillisecondCounter() < deadline)
        {
            {
                const juce::ScopedLock sl (outboxLock);
                if (outboxBytes == 0)
                    return;
            }
            juce::Thread::sleep (5);
        }
    }

    // Always blocking. A non-blocking JUCE read flips the socket mode.
    bool readExactly (void* dest, int count)
    {
        return count == 0 || socket->read (dest, count, true) == count;
    }

    bool handshake()
    {
        if (socket->waitUntilReady (true, handshakeTimeoutMs) != 1)
            return false;

        juce::MemoryBlock head;
        while (head.getSize() < maxHandshakeBytes)
        {
            char c = 0;
            if (! readExactly (&c, 1))
                return false;
            head.append (&c, 1);
            if (head.getSize() >= 4 && std::memcmp (static_cast<const char*> (head.getData()) + head.getSize() - 4, "\r\n\r\n", 4) == 0)
                break;
        }

        ws::HandshakeRequest request;
        if (! ws::parseHandshake (head.toString().upToFirstOccurrenceOf ("\r\n\r\n", false, false), request)
            || ! request.isUpgrade)
        {
            writeAll (*socket, "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n");
            return false;
        }

        // A web page may open loopback sockets. Pages always send an Origin.
        const bool fromBrowserPage = request.origin.isNotEmpty() && request.origin != "null";
        if (fromBrowserPage || request.query["token"] != owner.token)
        {
            writeAll (*socket, "HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n");
            return false;
        }

        writeAll (*socket, "HTTP/1.1 101 Switching Protocols\r\n"
                           "Upgrade: websocket\r\n"
                           "Connection: Upgrade\r\n"
                           "Sec-WebSocket-Accept: " + ws::acceptKey (request.key) + "\r\n\r\n");
        open = true;
        return true;
    }

    void readLoop()
    {
        juce::MemoryBlock message;
        int messageOpcode = 0;

        while (! threadShouldExit() && open)
        {
            uint8_t head[14];
            // Unmasked, the mask read would eat payload and stall.
            if (! readExactly (head, 2) || (head[1] & 0x80) == 0)
                return;

            const int lengthCode = head[1] & 0x7F;
            const int extra = (lengthCode == 126 ? 2 : lengthCode == 127 ? 8 : 0) + 4;
            if (! readExactly (head + 2, extra))
                return;

            uint64_t length = static_cast<uint64_t> (lengthCode);
            if (lengthCode == 126)
                length = (uint64_t (head[2]) << 8) | head[3];
            else if (lengthCode == 127)
                for (int i = 0; i < 8; ++i)
                    length = (i == 0 ? 0 : length << 8) | head[2 + i];
            if (length > maxMessageBytes)
                return;

            juce::MemoryBlock raw (head, static_cast<size_t> (2 + extra));
            raw.setSize (raw.getSize() + static_cast<size_t> (length));
            if (! readExactly (static_cast<uint8_t*> (raw.getData()) + 2 + extra, static_cast<int> (length)))
                return;

            {
                ws::Frame frame;
                if (ws::decodeFrame (raw.getData(), raw.getSize(), maxMessageBytes, frame) != static_cast<int64_t> (raw.getSize()))
                    return;

                if (frame.opcode == ws::close)
                {
                    sendFrame (ws::close, frame.payload.getData(), std::min<size_t> (frame.payload.getSize(), 2));
                    waitForEmptyOutbox (500);
                    return;
                }
                if (frame.opcode == ws::ping)
                {
                    sendFrame (ws::pong, frame.payload.getData(), frame.payload.getSize());
                    continue;
                }
                if (frame.opcode == ws::pong)
                    continue;

                if (frame.opcode != ws::continuation)
                {
                    message.reset();
                    messageOpcode = frame.opcode;
                }
                else if (messageOpcode == 0)
                {
                    return;
                }
                message.append (frame.payload.getData(), frame.payload.getSize());
                if (message.getSize() > maxMessageBytes)
                    return;

                if (frame.fin)
                {
                    if (messageOpcode == ws::text)
                        owner.callbacks.onMessage (id, juce::String::fromUTF8 (static_cast<const char*> (message.getData()),
                                                                               static_cast<int> (message.getSize())));
                    message.reset();
                    messageOpcode = 0;
                }
            }
        }
    }

    ControlServer& owner;
    std::unique_ptr<juce::StreamingSocket> socket;
    std::atomic<bool> open { false };
    std::atomic<bool> socketClosed { false };
    std::atomic<bool> finished { false };

    juce::CriticalSection outboxLock;
    std::deque<juce::MemoryBlock> outbox;
    size_t outboxBytes = 0;
    juce::WaitableEvent wake;
    Writer writer { *this };
};

ControlServer::ControlServer (Callbacks callbacksToUse)
    : juce::Thread ("Loom Control Server"), callbacks (std::move (callbacksToUse)) {}

ControlServer::~ControlServer()
{
    stop();
}

bool ControlServer::start (int preferredPort, const juce::String& tokenToUse)
{
    stop();
    token = tokenToUse;

    listener = std::make_unique<juce::StreamingSocket>();
    if (! listener->createListener (preferredPort, "127.0.0.1") && ! listener->createListener (0, "127.0.0.1"))
    {
        listener.reset();
        return false;
    }

    port = listener->getBoundPort();
    listening = true;
    startThread();
    return true;
}

void ControlServer::stop()
{
    if (! listening.exchange (false))
        return;

    stopThread (2000);
    listener->close();
    listener.reset();
    port = 0;

    std::vector<std::shared_ptr<Connection>> closing;
    {
        const juce::ScopedLock sl (connectionsLock);
        closing.swap (connections);
    }
    for (auto& c : closing)
        c->close();
    closing.clear();
}

int ControlServer::getClientCount() const
{
    const juce::ScopedLock sl (connectionsLock);
    int count = 0;
    for (const auto& c : connections)
        count += c->isOpen() ? 1 : 0;
    return count;
}

void ControlServer::send (int connectionId, const juce::String& text)
{
    std::shared_ptr<Connection> target;
    {
        const juce::ScopedLock sl (connectionsLock);
        for (const auto& c : connections)
            if (c->id == connectionId)
                target = c;
    }

    if (target != nullptr)
    {
        const auto utf8 = text.toUTF8();
        target->sendFrame (ws::text, utf8.getAddress(), utf8.sizeInBytes() - 1);
    }
}

void ControlServer::run()
{
    while (! threadShouldExit())
    {
        pruneFinished();

        if (listener->waitUntilReady (true, 200) != 1)
            continue;

        std::unique_ptr<juce::StreamingSocket> socket (listener->waitForNextConnection());
        if (socket == nullptr)
            continue;

        auto connection = std::make_shared<Connection> (*this, nextConnectionId++, std::move (socket));
        {
            const juce::ScopedLock sl (connectionsLock);
            connections.push_back (connection);
        }
        connection->startThread();
    }
}

void ControlServer::pruneFinished()
{
    std::vector<std::shared_ptr<Connection>> done;
    {
        const juce::ScopedLock sl (connectionsLock);
        for (auto it = connections.begin(); it != connections.end();)
        {
            if ((*it)->isFinished())
            {
                done.push_back (*it);
                it = connections.erase (it);
            }
            else
            {
                ++it;
            }
        }
    }
}

} // namespace loom
