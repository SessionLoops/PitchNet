#include "McpBridge.h"

#include "AppConnection.h"

#include <iostream>
#include <string>

#if JUCE_WINDOWS
 #include <fcntl.h>
 #include <io.h>
#endif

McpServer::ToolResult McpBridge::callTool(const juce::String& name, const juce::var& arguments)
{
    const auto sessions = AppConnection::findSessions();
    if (sessions.empty())
        return {"No PitchNet window allows AI access. Ask the user to open PitchNet, click AI at the "
                "bottom left and turn on Allow AI apps to edit.", true};

    if (name == "list_sessions")
    {
        juce::Array<juce::var> list;
        for (const auto& session : sessions)
        {
            juce::DynamicObject::Ptr item = new juce::DynamicObject();
            item->setProperty("session", session.id);
            const auto state = session.call("get_state", {});
            if (!state || !state->ok)
                continue; // closed meanwhile
            item->setProperty("state", juce::JSON::parse(state->text));
            list.add(juce::var(item.get()));
        }
        juce::DynamicObject::Ptr result = new juce::DynamicObject();
        result->setProperty("sessions", list);
        return {juce::JSON::toString(juce::var(result.get()), true), false};
    }

    const auto wanted = arguments["session"].toString();
    const AppConnection::Session* chosen = nullptr;
    for (const auto& session : sessions)
        if (session.id == wanted || (wanted.isEmpty() && sessions.size() == 1))
            chosen = &session;
    if (chosen == nullptr)
        return {wanted.isEmpty()
                    ? juce::String("Several PitchNet windows are open. Call list_sessions and pass the session to work on.")
                    : "There is no open PitchNet window with session \"" + wanted + "\". Call list_sessions.",
                true};

    const auto reply = chosen->call(name, arguments);
    if (!reply)
        return {"The connection to PitchNet was lost, so it is not known whether the call took effect. "
                "Check with get_state and get_notes before trying again.", true};
    return {reply->text, !reply->ok};
}

int McpBridge::run(const juce::String& version)
{
#if JUCE_WINDOWS
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    McpServer server(version, callTool);
    std::string line;
    while (std::getline(std::cin, line))
    {
        const auto reply = server.handle(juce::String::fromUTF8(line.data(), static_cast<int>(line.size())));
        if (reply.isNotEmpty())
            std::cout << reply.toRawUTF8() << "\n" << std::flush;
    }
    return 0;
}
