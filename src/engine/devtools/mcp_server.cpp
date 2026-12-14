// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Vladislav Tislenko (keklick1337)

#include "engine/devtools/mcp_server.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace sh::devtools::mcp {

namespace {

using json::Value;

constexpr std::size_t kMaxRequest = 4u << 20;  // bytes of one request, head and body
constexpr std::size_t kMaxConnections = 8;
constexpr const char* kLegacyVersions[] = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
constexpr const char* kMetaVersion = "io.modelcontextprotocol/protocolVersion";

// JSON-RPC and the protocol's own error codes.
constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;
constexpr int kInvalidParams = -32602;
constexpr int kHeaderMismatch = -32020;
constexpr int kUnsupportedVersion = -32022;

std::string lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string trimmed(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.remove_suffix(1);
    return std::string(text);
}

Value error_body(const Value& id, int code, const std::string& message, std::optional<Value> data = std::nullopt) {
    Value error = Value::empty_object();
    error.set("code", Value::from_integer(code));
    error.set("message", Value::from_string(message));
    if (data) error.set("data", std::move(*data));
    Value out = Value::empty_object();
    out.set("jsonrpc", Value::from_string("2.0"));
    out.set("id", id);
    out.set("error", std::move(error));
    return out;
}

HttpResponse error_response(int status, const Value& id, int code, const std::string& message,
                            std::optional<Value> data = std::nullopt) {
    return {status, json::write(error_body(id, code, message, std::move(data)))};
}

// "http://localhost:8765" and "http://127.0.0.1": a page of this machine. Anything else is another site's script
// reaching for the loopback port.
bool local_origin(std::string_view origin) {
    const std::size_t scheme = origin.find("://");
    if (scheme == std::string_view::npos) return false;
    std::string_view host = origin.substr(scheme + 3);
    if (host.starts_with("[::1]")) return true;
    host = host.substr(0, host.find_first_of(":/"));
    return host == "localhost" || host == "127.0.0.1";
}

bool local_host(std::string_view host) {
    if (host.starts_with("[::1]")) return true;
    host = host.substr(0, host.find(':'));
    return host == "localhost" || host == "127.0.0.1";
}

Value supported_versions(bool with_legacy) {
    Value list = Value::empty_array();
    list.array_mut().push_back(Value::from_string(std::string(kModernVersion)));
    if (with_legacy)
        for (const char* v : kLegacyVersions) list.array_mut().push_back(Value::from_string(v));
    return list;
}

Value capabilities() {
    Value caps = Value::empty_object();
    caps.set("tools", Value::empty_object());
    return caps;
}

#if defined(_WIN32)
using Socket = SOCKET;
constexpr int kSendFlags = 0;
bool would_block() { return WSAGetLastError() == WSAEWOULDBLOCK; }
#else
using Socket = int;
// A peer that went away answers a send with an error, not with a signal that ends the game.
#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif
bool would_block() { return errno == EAGAIN || errno == EWOULDBLOCK; }
#endif

Socket sock(std::intptr_t s) { return static_cast<Socket>(s); }

void close_socket(std::intptr_t s) {
#if defined(_WIN32)
    closesocket(static_cast<SOCKET>(s));
#else
    close(static_cast<int>(s));
#endif
}

void set_nonblocking(std::intptr_t s) {
#if defined(_WIN32)
    u_long on = 1;
    ioctlsocket(static_cast<SOCKET>(s), FIONBIO, &on);
#else
    fcntl(static_cast<int>(s), F_SETFL, fcntl(static_cast<int>(s), F_GETFL, 0) | O_NONBLOCK);
#endif
}

const char* status_text(int status) {
    switch (status) {
        case 200: return "OK";
        case 202: return "Accepted";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Content Too Large";
        default: return "Error";
    }
}

}  // namespace

std::string base64(const std::vector<std::uint8_t>& bytes) {
    static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::uint32_t a = bytes[i], b = i + 1 < bytes.size() ? bytes[i + 1] : 0,
                            c = i + 2 < bytes.size() ? bytes[i + 2] : 0;
        const std::uint32_t n = a << 16 | b << 8 | c;
        out += kDigits[n >> 18 & 63];
        out += kDigits[n >> 12 & 63];
        out += i + 1 < bytes.size() ? kDigits[n >> 6 & 63] : '=';
        out += i + 2 < bytes.size() ? kDigits[n & 63] : '=';
    }
    return out;
}

Protocol::Protocol(std::string server_name, std::string server_version, std::string instructions,
                   std::vector<Tool> tools, ToolCall call)
    : name_(std::move(server_name)),
      version_(std::move(server_version)),
      instructions_(std::move(instructions)),
      tools_(std::move(tools)),
      call_(std::move(call)) {}

HttpResponse Protocol::result_response(const Value& id, Value result, bool modern) const {
    if (modern) result.set("resultType", Value::from_string("complete"));
    Value out = Value::empty_object();
    out.set("jsonrpc", Value::from_string("2.0"));
    out.set("id", id);
    out.set("result", std::move(result));
    return {200, json::write(out)};
}

Value Protocol::tool_result(const ToolResult& result) const {
    Value content = Value::empty_array();
    Value text = Value::empty_object();
    text.set("type", Value::from_string("text"));
    text.set("text", Value::from_string(result.text));
    content.array_mut().push_back(std::move(text));
    if (!result.png.empty()) {
        Value image = Value::empty_object();
        image.set("type", Value::from_string("image"));
        image.set("data", Value::from_string(base64(result.png)));
        image.set("mimeType", Value::from_string("image/png"));
        content.array_mut().push_back(std::move(image));
    }
    Value out = Value::empty_object();
    out.set("content", std::move(content));
    if (result.structured) out.set("structuredContent", *result.structured);
    out.set("isError", Value::from_bool(result.error));
    return out;
}

std::optional<HttpResponse> Protocol::handle(const HttpRequest& request) {
    const Value no_id = Value::null_value();
    const auto header = [&request](const char* name) -> const std::string* {
        const auto it = request.headers.find(name);
        return it != request.headers.end() ? &it->second : nullptr;
    };
    if (const std::string* origin = header("origin"); origin != nullptr && !local_origin(*origin))
        return error_response(403, no_id, kInvalidRequest, "this server answers only pages of this machine");
    if (const std::string* host = header("host"); host != nullptr && !local_host(*host))
        return error_response(403, no_id, kInvalidRequest, "this server answers only on the loopback address");
    if (request.path != kEndpoint && !request.path.starts_with(std::string(kEndpoint) + "?"))
        return HttpResponse{404, {}};
    if (request.method != "POST") return HttpResponse{405, {}};

    Result<Value> parsed = json::parse(request.body);
    if (!parsed || !parsed.value().is_object())
        return error_response(400, no_id, kParseError, parsed ? "a JSON-RPC message is an object" : parsed.error());
    const Value& message = parsed.value();
    const Value* method = message.find("method");
    const Value* id_value = message.find("id");
    if (method == nullptr || !method->is_string())
        return error_response(400, no_id, kInvalidRequest, "a message needs a \"method\"");
    const Value* params = message.find("params");
    const Value* meta = params != nullptr ? params->find("_meta") : nullptr;
    const Value* meta_version = meta != nullptr ? meta->find(kMetaVersion) : nullptr;
    const std::string& name = method->string();
    // A notification: nothing to answer.
    if (id_value == nullptr) return HttpResponse{202, {}};
    const Value& id = *id_value;

    const std::string* header_version = header("mcp-protocol-version");
    const bool modern = (meta_version != nullptr && meta_version->is_string()) ||
                        (header_version != nullptr && *header_version == kModernVersion);
    if (modern) {
        const std::string in_body = meta_version != nullptr && meta_version->is_string() ? meta_version->string() : "";
        if (in_body != kModernVersion) {
            Value data = Value::empty_object();
            data.set("supported", supported_versions(false));
            data.set("requested", Value::from_string(in_body));
            return error_response(400, id, kUnsupportedVersion, "Unsupported protocol version", std::move(data));
        }
        if (header_version != nullptr && *header_version != in_body)
            return error_response(400, id, kHeaderMismatch,
                                  "Header mismatch: MCP-Protocol-Version header value '" + *header_version +
                                      "' does not match body value '" + in_body + "'");
        if (const std::string* in_header = header("mcp-method"); in_header != nullptr && *in_header != name)
            return error_response(400, id, kHeaderMismatch,
                                  "Header mismatch: Mcp-Method header value '" + *in_header +
                                      "' does not match body value '" + name + "'");
    }

    if (name == "initialize") {
        const Value* asked = params != nullptr ? params->find("protocolVersion") : nullptr;
        std::string version = kLegacyVersions[0];
        for (const char* v : kLegacyVersions)
            if (asked != nullptr && asked->is_string() && asked->string() == v) version = v;
        Value info = Value::empty_object();
        info.set("name", Value::from_string(name_));
        info.set("version", Value::from_string(version_));
        Value result = Value::empty_object();
        result.set("protocolVersion", Value::from_string(version));
        result.set("capabilities", capabilities());
        result.set("serverInfo", std::move(info));
        result.set("instructions", Value::from_string(instructions_));
        return result_response(id, std::move(result), false);
    }
    if (name == "server/discover") {
        Value info = Value::empty_object();
        info.set("name", Value::from_string(name_));
        info.set("version", Value::from_string(version_));
        Value result_meta = Value::empty_object();
        result_meta.set("io.modelcontextprotocol/serverInfo", std::move(info));
        Value result = Value::empty_object();
        result.set("supportedVersions", supported_versions(true));
        result.set("capabilities", capabilities());
        result.set("_meta", std::move(result_meta));
        result.set("instructions", Value::from_string(instructions_));
        return result_response(id, std::move(result), true);
    }
    if (name == "ping") return result_response(id, Value::empty_object(), modern);
    if (name == "tools/list") {
        Value list = Value::empty_array();
        for (const Tool& t : tools_) {
            Value tool = Value::empty_object();
            tool.set("name", Value::from_string(t.name));
            tool.set("description", Value::from_string(t.description));
            Result<Value> schema = json::parse(t.input_schema);
            tool.set("inputSchema", schema ? std::move(schema.value()) : Value::empty_object());
            list.array_mut().push_back(std::move(tool));
        }
        Value result = Value::empty_object();
        result.set("tools", std::move(list));
        return result_response(id, std::move(result), modern);
    }
    if (name == "tools/call") {
        const Value* tool = params != nullptr ? params->find("name") : nullptr;
        if (tool == nullptr || !tool->is_string())
            return error_response(modern ? 400 : 200, id, kInvalidParams, "tools/call needs the tool's \"name\"");
        if (const std::string* in_header = header("mcp-name"); modern && in_header != nullptr && *in_header != tool->string())
            return error_response(400, id, kHeaderMismatch,
                                  "Header mismatch: Mcp-Name header value '" + *in_header +
                                      "' does not match body value '" + tool->string() + "'");
        const bool known = std::any_of(tools_.begin(), tools_.end(),
                                       [tool](const Tool& t) { return t.name == tool->string(); });
        if (!known) return error_response(200, id, kInvalidParams, "Unknown tool: " + tool->string());
        const Value* arguments = params->find("arguments");
        const Value none = Value::empty_object();
        if (arguments != nullptr && !arguments->is_object())
            return error_response(200, id, kInvalidParams, "\"arguments\" is an object");
        const std::optional<ToolResult> done = call_(tool->string(), arguments != nullptr ? *arguments : none);
        if (!done) {
            pending_ = Pending{id, modern};
            return std::nullopt;
        }
        return result_response(id, tool_result(*done), modern);
    }
    return error_response(modern ? 404 : 200, id, kMethodNotFound, "Method not found: " + name);
}

HttpResponse Protocol::finish(const ToolResult& result) {
    if (!pending_) return {500, {}};
    const Pending p = std::move(*pending_);
    pending_.reset();
    return result_response(p.id, tool_result(result), p.modern);
}

// --- the listener ---

Server::~Server() { stop(); }

bool Server::start(int port, std::string* error) {
    stop();
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    const auto fail = [this, error](const char* what) {
        if (error != nullptr) *error = what;
        stop();
        return false;
    };
    listener_ = static_cast<std::intptr_t>(socket(AF_INET, SOCK_STREAM, 0));
    if (listener_ < 0) return fail("no socket");
    const int yes = 1;
    setsockopt(sock(listener_), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    // The loopback address alone: nothing outside this machine reaches the editor.
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(sock(listener_), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
        return fail("the port is taken");
    if (listen(sock(listener_), 4) != 0) return fail("cannot listen");
    socklen_t length = sizeof(address);
    getsockname(sock(listener_), reinterpret_cast<sockaddr*>(&address), &length);
    port_ = ntohs(address.sin_port);
    set_nonblocking(listener_);
    return true;
}

void Server::stop() {
    for (Connection& c : connections_) close_socket(c.socket);
    connections_.clear();
    if (listener_ >= 0) close_socket(listener_);
    listener_ = -1;
    port_ = 0;
}

void Server::respond(Connection& c, const HttpResponse& response) {
    c.out += "HTTP/1.1 " + std::to_string(response.status) + " " + status_text(response.status) + "\r\n";
    if (!response.body.empty()) c.out += "Content-Type: application/json\r\n";
    if (response.status == 405) c.out += "Allow: POST\r\n";
    c.out += "Content-Length: " + std::to_string(response.body.size()) + "\r\n\r\n" + response.body;
    c.waiting = false;
    ++served_;
}

void Server::complete(Protocol& protocol, const ToolResult& result) {
    const HttpResponse response = protocol.finish(result);
    for (Connection& c : connections_)
        if (c.waiting) respond(c, response);
}

void Server::poll(Protocol& protocol) {
    if (listener_ < 0) return;
    for (;;) {
        const std::intptr_t s = static_cast<std::intptr_t>(accept(sock(listener_), nullptr, nullptr));
        if (s < 0) break;
        if (connections_.size() >= kMaxConnections) {
            close_socket(s);
            continue;
        }
        set_nonblocking(s);
        connections_.push_back(Connection{s, {}, {}, false, false});
    }
    for (Connection& c : connections_) {
        char buffer[16384];
        for (;;) {
            const auto got = recv(sock(c.socket), buffer, sizeof(buffer), 0);
            if (got > 0) {
                c.in.append(buffer, static_cast<std::size_t>(got));
                if (c.in.size() > kMaxRequest) c.close_after = true;
                continue;
            }
            if (got == 0) c.close_after = true;  // the peer has closed; what is still to send goes first
            break;
        }
        // One request at a time, in order; while a tool's answer is pending nothing else is started.
        while (!c.waiting && !protocol.pending() && c.in.size() <= kMaxRequest) {
            const std::size_t head_end = c.in.find("\r\n\r\n");
            if (head_end == std::string::npos) break;
            HttpRequest request;
            std::size_t line_end = c.in.find("\r\n");
            const std::string first = c.in.substr(0, line_end);
            const std::size_t sp1 = first.find(' '), sp2 = first.rfind(' ');
            if (sp1 == std::string::npos || sp2 <= sp1) {
                c.close_after = true;
                c.in.clear();
                break;
            }
            request.method = first.substr(0, sp1);
            request.path = first.substr(sp1 + 1, sp2 - sp1 - 1);
            while (line_end < head_end) {
                const std::size_t start = line_end + 2;
                line_end = c.in.find("\r\n", start);
                const std::string line = c.in.substr(start, line_end - start);
                if (const std::size_t colon = line.find(':'); colon != std::string::npos)
                    request.headers[lower(line.substr(0, colon))] = trimmed(std::string_view(line).substr(colon + 1));
            }
            std::size_t length = 0;
            if (const auto it = request.headers.find("content-length"); it != request.headers.end())
                length = static_cast<std::size_t>(std::strtoull(it->second.c_str(), nullptr, 10));
            if (length > kMaxRequest) {
                respond(c, {413, {}});
                c.close_after = true;
                c.in.clear();
                break;
            }
            if (c.in.size() < head_end + 4 + length) break;
            request.body = c.in.substr(head_end + 4, length);
            c.in.erase(0, head_end + 4 + length);
            if (const std::optional<HttpResponse> response = protocol.handle(request)) {
                respond(c, *response);
            } else {
                c.waiting = true;
            }
        }
        while (!c.out.empty()) {
            const auto sent = send(sock(c.socket), c.out.data(),
                                   static_cast<int>(std::min<std::size_t>(c.out.size(), 1u << 20)), kSendFlags);
            if (sent <= 0) {
                if (!would_block()) {
                    c.out.clear();
                    c.close_after = true;
                }
                break;
            }
            c.out.erase(0, static_cast<std::size_t>(sent));
        }
    }
    std::erase_if(connections_, [](const Connection& c) {
        if (!(c.close_after && c.out.empty() && !c.waiting)) return false;
        close_socket(c.socket);
        return true;
    });
}

}  // namespace sh::devtools::mcp
