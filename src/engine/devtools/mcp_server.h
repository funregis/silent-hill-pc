// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)
//
// A small Model Context Protocol server for the map editor's automation (docs/modding/map-editor.md): an assistant
// program connects to it and drives the editor through tools, the same edits the editor's own panels make. The
// transport is the protocol's Streamable HTTP on the loopback address only: every JSON-RPC message is one POST to
// /mcp and is answered with one JSON object. Both shapes of the protocol are served: revision 2026-07-28, where
// every request carries its version and nothing is negotiated, and the earlier revisions, which open with
// `initialize`.
//
// Protocol is the message handling alone (no sockets: the unit tests drive it); Server is the listener, polled
// once a frame from the main thread, so a tool runs where the editor's own code runs.

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "formats/common/json.h"

namespace sh::devtools::mcp {

inline constexpr std::string_view kModernVersion = "2026-07-28";
inline constexpr std::string_view kEndpoint = "/mcp";

struct Tool {
    std::string name;
    std::string description;
    std::string input_schema;  // a JSON Schema object as text
};

struct ToolResult {
    bool error = false;
    std::string text;               // what the tool says; for a structured answer, its JSON text
    std::optional<json::Value> structured;
    std::vector<std::uint8_t> png;  // a picture to return with the text
};

// Runs a tool. Nothing: the answer comes later (a picture of the next frame); the host then calls
// Server::complete.
using ToolCall = std::function<std::optional<ToolResult>(const std::string& name, const json::Value& arguments)>;

struct HttpRequest {
    std::string method;                          // "POST"
    std::string path;                            // "/mcp"
    std::map<std::string, std::string> headers;  // names in lower case
    std::string body;
};

struct HttpResponse {
    int status = 200;
    std::string body;  // JSON; empty: no body
};

class Protocol {
public:
    Protocol(std::string server_name, std::string server_version, std::string instructions, std::vector<Tool> tools,
             ToolCall call);

    // Answers a request. Nothing: a tool's answer is pending, and finish() gives the response when it is there.
    std::optional<HttpResponse> handle(const HttpRequest& request);
    HttpResponse finish(const ToolResult& result);
    bool pending() const { return pending_.has_value(); }

private:
    struct Pending {
        json::Value id;
        bool modern = false;
    };
    HttpResponse result_response(const json::Value& id, json::Value result, bool modern) const;
    json::Value tool_result(const ToolResult& result) const;

    std::string name_, version_, instructions_;
    std::vector<Tool> tools_;
    ToolCall call_;
    std::optional<Pending> pending_;
};

std::string base64(const std::vector<std::uint8_t>& bytes);

class Server {
public:
    Server() = default;
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    ~Server();

    // Listens on 127.0.0.1:<port> (0: a free port). False with the reason in `error`.
    bool start(int port, std::string* error);
    void stop();
    bool running() const { return listener_ >= 0; }
    int port() const { return port_; }

    // Takes what the sockets have and answers the complete requests, one tool at a time. Never blocks.
    void poll(Protocol& protocol);
    // The answer of the tool poll() left pending.
    void complete(Protocol& protocol, const ToolResult& result);
    // Requests answered so far (the editor shows it).
    std::uint64_t served() const { return served_; }

private:
    struct Connection {
        std::intptr_t socket = -1;
        std::string in, out;
        bool waiting = false;  // its request's tool has not answered yet
        bool close_after = false;
    };
    void respond(Connection& c, const HttpResponse& response);

    std::intptr_t listener_ = -1;
    int port_ = 0;
    std::vector<Connection> connections_;
    std::uint64_t served_ = 0;
};

}  // namespace sh::devtools::mcp
