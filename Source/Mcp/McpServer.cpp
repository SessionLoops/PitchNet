#include "McpServer.h"

#include "McpTools.h"

namespace
{
constexpr auto kCurrentRevision = "2026-07-28";
const juce::StringArray kInitializeRevisions{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;
constexpr int kInvalidParams = -32602;
constexpr int kUnsupportedProtocolVersion = -32022;

const juce::Identifier kVersionKey("io.modelcontextprotocol/protocolVersion");
const juce::Identifier kCapabilitiesKey("io.modelcontextprotocol/clientCapabilities");
const juce::Identifier kServerInfoKey("io.modelcontextprotocol/serverInfo");

juce::String message(const juce::var& id, const juce::Identifier& kind, const juce::var& content)
{
    juce::DynamicObject::Ptr object = new juce::DynamicObject();
    object->setProperty("jsonrpc", "2.0");
    object->setProperty("id", id);
    object->setProperty(kind, content);
    return juce::JSON::toString(juce::var(object.get()), true);
}

juce::String error(const juce::var& id, int code, const juce::String& text,
                   const juce::var& data = {})
{
    juce::DynamicObject::Ptr object = new juce::DynamicObject();
    object->setProperty("code", code);
    object->setProperty("message", text);
    if (!data.isVoid())
        object->setProperty("data", data);
    return message(id, "error", juce::var(object.get()));
}
} // namespace

juce::String McpServer::handle(const juce::String& line)
{
    if (line.trim().isEmpty())
        return {};

    juce::var request;
    if (juce::JSON::parse(line, request).failed())
        return error({}, kParseError, "Parse error");
    if (!request.isObject() || !request["method"].isString())
        // An answer to something we never asked, or not JSON-RPC at all.
        return request["result"].isVoid() && request["error"].isVoid()
                   ? error(request["id"], kInvalidRequest, "Invalid request")
                   : juce::String();

    const auto id = request["id"];
    if (!request.hasProperty("id"))
        return {}; // a notification
    if (!id.isString() && !id.isInt() && !id.isInt64())
        return error({}, kInvalidRequest, "Invalid request: id must be a string or a whole number");

    const auto method = request["method"].toString();
    const auto params = request["params"];
    const auto meta = params["_meta"];

    juce::DynamicObject::Ptr serverInfo = new juce::DynamicObject();
    serverInfo->setProperty("name", "pitchnet");
    serverInfo->setProperty("title", "PitchNet");
    serverInfo->setProperty("version", version);
    juce::DynamicObject::Ptr capabilities = new juce::DynamicObject();
    capabilities->setProperty("tools", juce::var(new juce::DynamicObject()));

    if (method == "initialize")
    {
        const auto requested = params["protocolVersion"].toString();
        initialized = true;
        juce::DynamicObject::Ptr result = new juce::DynamicObject();
        result->setProperty("protocolVersion", kInitializeRevisions.contains(requested)
                                                   ? requested : kInitializeRevisions[0]);
        result->setProperty("capabilities", juce::var(capabilities.get()));
        result->setProperty("serverInfo", juce::var(serverInfo.get()));
        result->setProperty("instructions", McpTools::getInstructions());
        return message(id, "result", juce::var(result.get()));
    }

    const bool current = meta.hasProperty(kVersionKey);
    if (current)
    {
        const auto requested = meta[kVersionKey].toString();
        if (requested != kCurrentRevision)
        {
            juce::DynamicObject::Ptr data = new juce::DynamicObject();
            data->setProperty("supported", juce::Array<juce::var>{kCurrentRevision});
            data->setProperty("requested", requested);
            return error(id, kUnsupportedProtocolVersion, "Unsupported protocol version",
                         juce::var(data.get()));
        }
        if (!meta[kCapabilitiesKey].isObject())
            return error(id, kInvalidParams, "Missing _meta " + kCapabilitiesKey.toString());
    }
    else if (!initialized)
        return error(id, kInvalidParams,
                     "Missing _meta " + kVersionKey.toString() + " (or open with initialize)");

    // The current revision says on every result what it is and who sent it.
    const auto reply = [&](juce::DynamicObject::Ptr result, bool cacheable) {
        if (current)
        {
            juce::DynamicObject::Ptr resultMeta = new juce::DynamicObject();
            resultMeta->setProperty(kServerInfoKey, juce::var(serverInfo.get()));
            result->setProperty("_meta", juce::var(resultMeta.get()));
            result->setProperty("resultType", "complete");
            if (cacheable)
            {
                result->setProperty("ttlMs", 3600000);
                result->setProperty("cacheScope", "public");
            }
        }
        return message(id, "result", juce::var(result.get()));
    };

    if (method == "server/discover" && current)
    {
        juce::DynamicObject::Ptr result = new juce::DynamicObject();
        result->setProperty("supportedVersions", juce::Array<juce::var>{kCurrentRevision});
        result->setProperty("capabilities", juce::var(capabilities.get()));
        result->setProperty("instructions", McpTools::getInstructions());
        return reply(result, true);
    }
    if (method == "ping" && !current)
        return reply(new juce::DynamicObject(), false);
    if (method == "tools/list")
    {
        juce::DynamicObject::Ptr result = new juce::DynamicObject();
        result->setProperty("tools", McpTools::getDescriptions());
        return reply(result, true);
    }
    if (method == "tools/call")
    {
        const auto name = params["name"].toString();
        if (!McpTools::exists(name))
            return error(id, kInvalidParams, "Unknown tool: " + name);
        const auto arguments = params["arguments"];
        if (!arguments.isVoid() && !arguments.isObject())
            return error(id, kInvalidParams, "arguments must be an object");

        const auto outcome = callTool(name, arguments);
        juce::DynamicObject::Ptr text = new juce::DynamicObject();
        text->setProperty("type", "text");
        text->setProperty("text", outcome.text);
        juce::DynamicObject::Ptr result = new juce::DynamicObject();
        result->setProperty("content", juce::Array<juce::var>{juce::var(text.get())});
        result->setProperty("isError", outcome.isError);
        return reply(result, false);
    }
    return error(id, kMethodNotFound, "Method not found: " + method);
}
