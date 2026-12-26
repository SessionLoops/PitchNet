#pragma once

#include "../JuceHeader.h"

#include <atomic>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

/**
 * How the bridge that AI apps start (McpBridge) reaches the open PitchNet
 * window: a socket on this computer only (127.0.0.1), one JSON object per line.
 *
 * The window picks a free port and a new random token each time and writes both
 * to a file that only this user account can read. Every request must carry the
 * token, so another account, or a web page poking at local ports, gets nothing.
 */
namespace AppConnection
{
struct Reply
{
    bool ok = false;
    juce::String text; // JSON, or what went wrong when !ok
};

/** The window's side. Runs only while the user allows AI access. */
class Server
{
public:
    // Called on the message thread; done may be called later, once.
    using Handler = std::function<void(const juce::String& command, const juce::var& arguments,
                                       std::function<void(const Reply&)> done)>;

    explicit Server(Handler handler);
    ~Server(); // message thread

    bool start();
    void stop();
    bool isRunning() const { return listener != nullptr; }

private:
    struct Client
    {
        std::unique_ptr<juce::StreamingSocket> socket;
        std::thread thread;
        std::atomic<bool> finished{false};
    };

    void acceptClients();
    void serve(juce::StreamingSocket& socket);
    Reply handle(const juce::String& line, bool& authorized);

    std::shared_ptr<Handler> handler; // calls still queued when we stop find it gone
    std::unique_ptr<juce::StreamingSocket> listener;
    std::thread acceptThread;
    std::list<Client> clients; // accept thread only, until it has ended
    std::atomic<bool> stopping{false};
    juce::String token;
    juce::File file;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Server)
};

/** The bridge's side: one window that allows AI access. */
struct Session
{
    juce::String id;
    int port = 0;
    juce::String token;

    // Nothing when the window can't be reached.
    std::optional<Reply> call(const juce::String& command, const juce::var& arguments) const;
};
std::vector<Session> findSessions();

// Where windows leave their files; tests use a folder of their own.
void setFolder(const juce::File& folder);
} // namespace AppConnection
