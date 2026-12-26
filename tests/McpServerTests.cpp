// The protocol side of AI access, and the connection between the bridge and
// the window: no window or project involved.
#include "../Source/Mcp/AppConnection.h"
#include "../Source/Mcp/McpBridge.h"
#include "../Source/Mcp/McpTools.h"
#include "TestAssert.h"

#include <iostream>
#include <thread>

#if !JUCE_WINDOWS
 #include <sys/stat.h>
#endif

namespace
{
const juce::String kMeta = R"("_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}})";

McpServer::ToolResult echo(const juce::String& name, const juce::var& arguments)
{
    return {name + " " + juce::JSON::toString(arguments, true), name == "history"};
}
juce::var ask(McpServer& server, const juce::String& line)
{
    const auto reply = server.handle(line);
    CHECK(reply.isNotEmpty());
    CHECK(!reply.containsChar('\n')); // one message, one line
    const auto json = juce::JSON::parse(reply);
    CHECK(json["jsonrpc"].toString() == "2.0");
    return json;
}
int errorCode(const juce::var& reply) { return static_cast<int>(reply["error"]["code"]); }

void testCurrentRevision()
{
    McpServer server("1.2.3", echo);
    auto reply = ask(server, R"({"jsonrpc":"2.0","id":"d","method":"server/discover","params":{)" + kMeta + "}}");
    CHECK(reply["id"].toString() == "d");
    CHECK(reply["result"]["supportedVersions"][0].toString() == "2026-07-28");
    CHECK(reply["result"]["resultType"].toString() == "complete");
    CHECK(reply["result"]["capabilities"]["tools"].isObject());
    CHECK(reply["result"]["_meta"]["io.modelcontextprotocol/serverInfo"]["version"].toString() == "1.2.3");
    CHECK(reply["result"].hasProperty("ttlMs") && reply["result"]["cacheScope"].toString() == "public");

    reply = ask(server, R"({"jsonrpc":"2.0","id":7,"method":"tools/list","params":{)" + kMeta + "}}");
    CHECK(static_cast<int>(reply["id"]) == 7);
    CHECK(reply["result"]["tools"].size() == 28);
    for (const auto& tool : *reply["result"]["tools"].getArray())
    {
        CHECK(McpTools::exists(tool["name"].toString()));
        CHECK(tool["description"].toString().isNotEmpty());
        CHECK(tool["inputSchema"]["type"].toString() == "object");
    }

    reply = ask(server, R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"get_notes","arguments":{"limit":3},)" + kMeta + "}}");
    CHECK(reply["result"]["content"][0]["text"].toString() == "get_notes {\"limit\": 3}");
    CHECK(!static_cast<bool>(reply["result"]["isError"]));
    reply = ask(server, R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"history",)" + kMeta + "}}");
    CHECK(static_cast<bool>(reply["result"]["isError"]));

    CHECK(errorCode(ask(server, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})")) == -32602);
    CHECK(errorCode(ask(server, R"({"jsonrpc":"2.0","id":1,"method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28"}}})")) == -32602);
    reply = ask(server, R"({"jsonrpc":"2.0","id":1,"method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"1900-01-01"}}})");
    CHECK(errorCode(reply) == -32022);
    CHECK(reply["error"]["data"]["requested"].toString() == "1900-01-01");
    CHECK(errorCode(ask(server, R"({"jsonrpc":"2.0","id":1,"method":"nope","params":{)" + kMeta + "}}")) == -32601);
    CHECK(errorCode(ask(server, R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"rm",)" + kMeta + "}}")) == -32602);
}

void testInitializeRevisions()
{
    McpServer server("1.2.3", echo);
    auto reply = ask(server, R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"x","version":"1"}}})");
    CHECK(reply["result"]["protocolVersion"].toString() == "2025-06-18");
    CHECK(server.handle(R"({"jsonrpc":"2.0","method":"notifications/initialized"})").isEmpty());
    reply = ask(server, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    CHECK(reply["result"]["tools"].size() == 28);
    CHECK(!reply["result"].hasProperty("resultType"));
    CHECK(ask(server, R"({"jsonrpc":"2.0","id":2,"method":"ping"})")["result"].isObject());
    reply = ask(server, R"({"jsonrpc":"2.0","id":3,"method":"initialize","params":{"protocolVersion":"2099-01-01"}})");
    CHECK(reply["result"]["protocolVersion"].toString() == "2025-11-25");
}

void testBadInput()
{
    McpServer server("1", echo);
    CHECK(server.handle("").isEmpty());
    CHECK(errorCode(ask(server, "{nope")) == -32700);
    CHECK(errorCode(ask(server, "[]")) == -32600);
    CHECK(errorCode(ask(server, "3")) < 0);
    CHECK(errorCode(ask(server, R"({"jsonrpc":"2.0","id":null,"method":"ping"})")) == -32600);
    CHECK(server.handle(R"({"jsonrpc":"2.0","id":4,"result":{}})").isEmpty());
}

// Runs one bridge call on its own thread, as the bridge is its own process.
McpServer::ToolResult call(const juce::String& name, const juce::var& arguments = {})
{
    McpServer::ToolResult result;
    std::atomic<bool> done{false};
    std::thread thread([&] { result = McpBridge::callTool(name, arguments); done = true; });
    while (!done)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    thread.join();
    return result;
}

void testConnection()
{
    const auto folder = juce::File::createTempFile("ai");
    AppConnection::setFolder(folder);
    CHECK(call("get_state").isError); // nothing is open
    CHECK(call("get_state").text.contains("AI access"));

    juce::String seen;
    AppConnection::Server window([&](const juce::String& command, const juce::var& arguments, auto done) {
        CHECK(juce::MessageManager::getInstance()->isThisTheMessageThread());
        seen = command + juce::JSON::toString(arguments, true);
        if (command == "get_state")
            return done({true, R"({"n":1})"});
        if (command == "edit_notes") // later, and long, with a line break and accents
            return juce::Timer::callAfterDelay(50, [done] {
                done({true, "\n" + juce::String::repeatedString(juce::String::fromUTF8("é音"), 200000)});
            });
        done({false, "no"});
    });
    CHECK(window.start());
    auto files = folder.findChildFiles(juce::File::findFiles, false);
    CHECK(files.size() == 1);
#if !JUCE_WINDOWS
    struct stat info {};
    CHECK(::stat(files[0].getFullPathName().toRawUTF8(), &info) == 0 && (info.st_mode & 0777) == 0600);
    CHECK(::stat(folder.getFullPathName().toRawUTF8(), &info) == 0 && (info.st_mode & 0777) == 0700);
#endif

    CHECK(call("get_state").text == R"({"n":1})");
    const auto big = call("edit_notes", juce::JSON::parse(R"({"edits":[1]})"));
    CHECK(!big.isError && big.text.length() == 400001);
    CHECK(seen == R"(edit_notes{"edits": [1]})");
    CHECK(call("history").isError);

    // Without the token nothing runs, and the connection is dropped.
    const auto port = static_cast<int>(juce::JSON::parse(files[0])["port"]);
    seen.clear();
    for (const juce::String text : {"{\"command\":\"get_state\"}\n", "{\"token\":\"\",\"command\":\"get_state\"}\n",
                                    "POST / HTTP/1.1\r\nHost: x\r\n\r\n{}\n"})
    {
        juce::StreamingSocket socket;
        CHECK(socket.connect("127.0.0.1", port, 1000));
        CHECK(socket.write(text.toRawUTF8(), static_cast<int>(text.getNumBytesAsUTF8())) > 0);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
        char data[64];
        CHECK(socket.waitUntilReady(true, 1000) != 0 && socket.read(data, 64, false) <= 0);
    }
    CHECK(seen.isEmpty());

    // Two windows: the bridge asks which.
    {
        AppConnection::Server second([](const auto&, const auto&, auto done) { done({true, R"({"n":2})"}); });
        CHECK(second.start());
        CHECK(call("get_state").isError);
        const auto list = juce::JSON::parse(call("list_sessions").text)["sessions"];
        CHECK(list.size() == 2);
        for (const auto& item : *list.getArray())
        {
            juce::DynamicObject::Ptr arguments = new juce::DynamicObject();
            arguments->setProperty("session", item["session"]);
            CHECK(juce::JSON::parse(call("get_state", juce::var(arguments.get())).text)["n"] == item["state"]["n"]);
        }
        CHECK(call("get_state", juce::JSON::parse(R"({"session":"zz"})")).isError);
    }
    CHECK(!call("get_state").isError); // one again

    // A file left by a crash is passed over and cleaned up.
    const auto stale = folder.getChildFile("dead.json");
    stale.replaceWithText(R"({"port":1,"token":"x"})");
    CHECK(!call("get_state").isError);
    CHECK(!stale.exists());

    // Closing the window while a call waits for its reply: neither hangs.
    AppConnection::Server silent([](const auto&, const auto&, auto) {});
    window.stop();
    CHECK(folder.getNumberOfChildFiles(juce::File::findFiles) == 0);
    CHECK(silent.start());
    std::atomic<bool> done{false};
    McpServer::ToolResult result;
    std::thread waiting([&] { result = McpBridge::callTool("edit_notes", {}); done = true; });
    juce::MessageManager::getInstance()->runDispatchLoopUntil(400);
    CHECK(!done);
    silent.stop();
    waiting.join();
    CHECK(result.isError);
    folder.deleteRecursively();
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    testCurrentRevision();
    testInitializeRevisions();
    testBadInput();
    testConnection();
    std::cout << "MCP server tests passed\n";
}
