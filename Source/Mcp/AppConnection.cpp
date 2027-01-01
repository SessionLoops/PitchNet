#include "AppConnection.h"

#include "../Utils/PlatformPaths.h"

#include <algorithm>
#include <random>

#if JUCE_WINDOWS
 #include <winsock2.h>
#else
 #include <cerrno>
 #include <fcntl.h>
 #include <sys/socket.h>
 #include <sys/stat.h>
 #include <unistd.h>
#endif

namespace
{
constexpr size_t kMaxLineBytes = 8 * 1024 * 1024;
constexpr int kMaxClients = 16;
constexpr int kPollMs = 100;
constexpr int kSendStallMs = 5000; // nothing taken for this long: the other side is stuck
constexpr int kClientReplyMs = 90000; // more than a command ever takes

juce::File& folderOverride()
{
    static juce::File folder;
    return folder;
}

juce::File getFolder()
{
    return folderOverride() != juce::File{}
               ? folderOverride()
               : PlatformPaths::getConfigDirectory().getChildFile("ai-access");
}

juce::String randomHex(int bytes)
{
    std::random_device random; // the system's secure generator
    juce::String text;
    for (int i = 0; i < bytes; ++i)
        text << juce::String::toHexString(static_cast<int>(random() & 0xffu)).paddedLeft('0', 2);
    return text;
}

// Creates a file only this user can read. On Windows the settings folder is
// already private to the account.
bool writePrivateFile(const juce::File& file, const juce::String& text)
{
    if (!file.getParentDirectory().createDirectory())
        return false;
#if JUCE_WINDOWS
    return file.replaceWithText(text);
#else
    ::chmod(file.getParentDirectory().getFullPathName().toRawUTF8(), 0700);
    const int handle = ::open(file.getFullPathName().toRawUTF8(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (handle < 0)
        return false;
    const auto bytes = text.getNumBytesAsUTF8();
    const bool written = ::write(handle, text.toRawUTF8(), bytes) == static_cast<ssize_t>(bytes);
    ::close(handle);
    return written;
#endif
}

// False when the connection ends, keepWaiting says no or the other side is stuck.
bool sendLine(juce::StreamingSocket& socket, const juce::String& line,
              const std::function<bool()>& keepWaiting)
{
    const auto text = line + "\n";
    const char* data = text.toRawUTF8();
    size_t left = text.getNumBytesAsUTF8();
    // Not StreamingSocket::write: once the other side has gone, that would end
    // the whole app with SIGPIPE.
    int flags = 0;
#if JUCE_LINUX || JUCE_BSD
    flags = MSG_NOSIGNAL;
#elif JUCE_MAC
    const int on = 1;
    ::setsockopt(socket.getRawSocketHandle(), SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
    int stalledMs = 0;
    while (left > 0)
    {
        if (!keepWaiting())
            return false;
        const int part = static_cast<int>(std::min<size_t>(left, 1 << 20));
#if JUCE_WINDOWS
        const auto sent = ::send(static_cast<SOCKET>(socket.getRawSocketHandle()), data, part, flags);
#else
        const auto sent = ::send(socket.getRawSocketHandle(), data, static_cast<size_t>(part), flags);
        if (sent < 0 && errno == EINTR)
            continue;
#endif
        // StreamingSocket::read leaves the socket non-blocking, so a line longer
        // than the system's send buffer (small on macOS) goes out in pieces.
#if JUCE_WINDOWS
        const bool full = sent < 0 && WSAGetLastError() == WSAEWOULDBLOCK;
#else
        const bool full = sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
#endif
        if (full)
        {
            const int ready = socket.waitUntilReady(false, kPollMs);
            if (ready < 0 || (ready == 0 && (stalledMs += kPollMs) >= kSendStallMs))
                return false;
            continue;
        }
        if (sent <= 0)
            return false;
        stalledMs = 0;
        data += sent;
        left -= static_cast<size_t>(sent);
    }
    return true;
}

// The next line, or nothing when the connection ends, keepWaiting says no or
// the line is absurdly long.
std::optional<juce::String> readLine(juce::StreamingSocket& socket, std::string& buffer,
                                     const std::function<bool()>& keepWaiting)
{
    size_t searched = 0;
    for (;;)
    {
        if (const auto end = buffer.find('\n', searched); end != std::string::npos)
        {
            const auto line = juce::String::fromUTF8(buffer.data(), static_cast<int>(end));
            buffer.erase(0, end + 1);
            return line;
        }
        searched = buffer.size();
        if (buffer.size() > kMaxLineBytes || !keepWaiting())
            return std::nullopt;

        const int ready = socket.waitUntilReady(true, kPollMs);
        if (ready < 0)
            return std::nullopt;
        if (ready == 0)
            continue;
        char data[16384];
        const int count = socket.read(data, static_cast<int>(sizeof(data)), false);
        if (count <= 0)
            return std::nullopt;
        buffer.append(data, static_cast<size_t>(count));
    }
}

juce::String toLine(const AppConnection::Reply& reply)
{
    juce::DynamicObject::Ptr object = new juce::DynamicObject();
    object->setProperty("ok", reply.ok);
    object->setProperty("text", reply.text);
    return juce::JSON::toString(juce::var(object.get()), true);
}
} // namespace

namespace AppConnection
{
void setFolder(const juce::File& folder) { folderOverride() = folder; }

//==============================================================================
Server::Server(Handler newHandler) : handler(std::make_shared<Handler>(std::move(newHandler))) {}

Server::~Server()
{
    handler.reset();
    stop();
}

bool Server::start()
{
    if (isRunning())
        return true;

    auto socket = std::make_unique<juce::StreamingSocket>();
    if (!socket->createListener(0, "127.0.0.1"))
        return false;

    token = randomHex(32);
    file = getFolder().getChildFile(randomHex(4) + ".json");
    juce::DynamicObject::Ptr object = new juce::DynamicObject();
    object->setProperty("port", socket->getBoundPort());
    object->setProperty("token", token);
    if (!writePrivateFile(file, juce::JSON::toString(juce::var(object.get()), true)))
        return false;

    stopping = false;
    listener = std::move(socket);
    acceptThread = std::thread([this] { acceptClients(); });
    return true;
}

void Server::stop()
{
    if (!isRunning())
        return;
    file.deleteFile();
    stopping = true; // every wait below looks at this
    acceptThread.join();
    listener.reset();
}

void Server::acceptClients()
{
    while (!stopping)
    {
        const int ready = listener->waitUntilReady(true, kPollMs);
        for (auto client = clients.begin(); client != clients.end();)
        {
            if (client->finished)
            {
                client->thread.join();
                client = clients.erase(client);
            }
            else
                ++client;
        }
        if (ready < 0)
            juce::Thread::sleep(kPollMs);
        if (ready <= 0 || stopping)
            continue;

        std::unique_ptr<juce::StreamingSocket> socket(listener->waitForNextConnection());
        if (socket == nullptr || clients.size() >= kMaxClients)
            continue;
        auto& client = clients.emplace_back();
        client.socket = std::move(socket);
        client.thread = std::thread([this, &client] {
            serve(*client.socket);
            client.socket->close();
            client.finished = true;
        });
    }
    for (auto& client : clients)
        client.thread.join();
    clients.clear();
}

void Server::serve(juce::StreamingSocket& socket)
{
    std::string buffer;
    bool authorized = true;
    while (authorized)
    {
        const auto line = readLine(socket, buffer, [this] { return !stopping.load(); });
        if (!line)
            return;
        const auto reply = handle(*line, authorized);
        if (!authorized || !sendLine(socket, toLine(reply), [this] { return !stopping.load(); }))
            return;
    }
}

Reply Server::handle(const juce::String& line, bool& authorized)
{
    const auto request = juce::JSON::parse(line);
    authorized = token.isNotEmpty() && request["token"].toString() == token;
    if (!authorized)
        return {};

    struct Pending
    {
        juce::WaitableEvent done;
        Reply reply;
    };
    auto pending = std::make_shared<Pending>();
    juce::MessageManager::callAsync(
        [weak = std::weak_ptr<Handler>(handler), pending, command = request["command"].toString(),
         arguments = request["arguments"]] {
            if (const auto handle = weak.lock())
                (*handle)(command, arguments, [pending](const Reply& reply) {
                    pending->reply = reply;
                    pending->done.signal();
                });
        });
    // The window may be closing, with the message thread waiting for us.
    while (!pending->done.wait(kPollMs))
        if (stopping)
            return {false, "PitchNet stopped AI access."};
    return pending->reply;
}

//==============================================================================
std::optional<Reply> Session::call(const juce::String& command, const juce::var& arguments) const
{
    juce::StreamingSocket socket;
    if (!socket.connect("127.0.0.1", port, 3000))
        return std::nullopt;

    juce::DynamicObject::Ptr request = new juce::DynamicObject();
    request->setProperty("token", token);
    request->setProperty("command", command);
    request->setProperty("arguments", arguments);
    if (!sendLine(socket, juce::JSON::toString(juce::var(request.get()), true), [] { return true; }))
        return std::nullopt;

    std::string buffer;
    const auto end = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(kClientReplyMs);
    const auto line = readLine(socket, buffer, [end] { return juce::Time::getMillisecondCounter() < end; });
    if (!line)
        return std::nullopt;
    const auto reply = juce::JSON::parse(*line);
    if (!reply.isObject())
        return std::nullopt;
    return Reply{static_cast<bool>(reply["ok"]), reply["text"].toString()};
}

std::vector<Session> findSessions()
{
    std::vector<Session> sessions;
    auto files = getFolder().findChildFiles(juce::File::findFiles, false, "*.json");
    files.sort();
    for (const auto& file : files)
    {
        const auto json = juce::JSON::parse(file);
        Session session{file.getFileNameWithoutExtension(), static_cast<int>(json["port"]),
                        json["token"].toString()};
        if (session.port <= 0 || session.port > 65535 || session.token.isEmpty())
            continue;
        juce::StreamingSocket probe;
        if (probe.connect("127.0.0.1", session.port, 3000))
            sessions.push_back(std::move(session));
        else
            file.deleteFile(); // left behind by a window that crashed
    }
    return sessions;
}
} // namespace AppConnection
