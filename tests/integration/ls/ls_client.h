// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// A small LSP test client. It runs hot::ls::run_server() on a thread of the test process and
// talks to it over two pipes.
#pragma once

#include "jsonrpc.h"
#include "server.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#ifdef _WIN32
    #include <io.h>
#else
    #include "hot/runtime/process.h"

    #include <unistd.h>
#endif

// Close a pipe end. The MSVC CRT has the POSIX name close only as a deprecated name (C4996).
inline int ls_close_fd(int fd)
{
#ifdef _WIN32
    return _close(fd);
#else
    return ::close(fd);
#endif
}

namespace ls_test
{

using json = nlohmann::json;

// A pipe whose ends a child process (clangd) does not get. Else the end of the input never comes.
// POSIX: FD_CLOEXEC (hot/runtime/process.h). Windows: a C runtime pipe in binary mode that a child does not inherit.
inline int make_pipe(int fds[2])
{
#ifdef _WIN32
    return _pipe(fds, 1 << 16, _O_BINARY | _O_NOINHERIT);
#else
    return hot::detail::pipe_cloexec(fds);
#endif
}

class LsClient
{
public:
    explicit LsClient(const hot::ls::ServerOptions& options)
    {
        if (make_pipe(to_server_) != 0 || make_pipe(from_server_) != 0)
            std::abort();
        server_ = std::thread([this, options]
        {
            exit_code_ = hot::ls::run_server(to_server_[0], from_server_[1], options);
            ls_close_fd(from_server_[1]);
        });
        reader_ = std::thread([this]
        {
            hot::ls::MessageReader r(from_server_[0]);
            std::string body;
            while (r.read(body))
            {
                std::lock_guard<std::mutex> lock(mutex_);
                messages_.push_back(json::parse(body));
                cv_.notify_all();
            }
            std::lock_guard<std::mutex> lock(mutex_);
            eof_ = true;
            cv_.notify_all();
        });
    }
    ~LsClient() { stop(); }

    // Sends a request and waits for its response. Gives the full response, or null.
    json request(const std::string& method, json params, int timeout_ms = 120000 * hot::ls::time_scale())
    {
        const int id = next_id_++;
        send({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}});
        return wait(
            [&](const json& m) { return m.contains("id") && m["id"] == id && !m.contains("method"); }, timeout_ms);
    }
    // HOT-94: a cold document gives null or an empty list at first (a request waits at most 1 s for
    // clangd). This asks again until the result has content. An "isIncomplete" completion with no items
    // has no content (HOT-196). Up to "tries" times (about 10 s), 250 ms apart.
    json request_answered(const std::string& method, const json& params, int tries = 40 * hot::ls::time_scale())
    {
        json r;
        for (int i = 0; i < tries; ++i)
        {
            r = request(method, params);
            const bool has = r.contains("result") && !r["result"].is_null()
                && !(r["result"].is_array() && r["result"].empty())
                && !(r["result"].is_object() && r["result"].value("isIncomplete", false)
                    && r["result"].value("items", json::array()).empty());
            if (has)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        return r;
    }
    // A completion list that is not "isIncomplete" (HOT-196: a slow clangd, as on a CI runner, gives the
    // script part first). Asks again every 250 ms, up to "tries" times.
    json request_complete(const json& params, int tries = 60 * hot::ls::time_scale())
    {
        json r;
        for (int i = 0; i < tries; ++i)
        {
            r = request("textDocument/completion", params);
            if (r.contains("result") && r["result"].is_object() && !r["result"].value("isIncomplete", false))
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        return r;
    }
    // Sends a request and does not wait. Gives the id. wait_response takes the response.
    int send_request(const std::string& method, json params)
    {
        const int id = next_id_++;
        send({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}});
        return id;
    }
    json wait_response(int id, int timeout_ms = 120000 * hot::ls::time_scale())
    {
        return wait([&](const json& m) { return m.contains("id") && m["id"] == id && !m.contains("method"); }, timeout_ms);
    }
    // Closes the input of the server. The server reads the end of the input.
    void close_input()
    {
        std::lock_guard<std::mutex> lock(write_mutex_);
        if (to_server_[1] >= 0)
            ls_close_fd(to_server_[1]);
        to_server_[1] = -1;
    }
    void notify(const std::string& method, json params)
    {
        send({{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}});
    }
    // Answers a request of the server.
    void respond(const json& id, json result)
    {
        send({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}});
    }
    // Waits for any message that "match" accepts and removes it. Gives null on a timeout.
    json wait_message(const std::function<bool(const json&)>& match, int timeout_ms) { return wait(match, timeout_ms); }
    // Waits for a notification that "match" accepts and removes it. Gives null on a timeout.
    json wait_notification(
        const std::string& method, const std::function<bool(const json&)>& match, int timeout_ms = 120000 * hot::ls::time_scale())
    {
        return wait([&](const json& m) { return m.value("method", std::string()) == method && match(m["params"]); },
            timeout_ms);
    }

    // initialize and initialized. Gives the result of initialize.
    json initialize(const std::string& root_uri)
    {
        json r =
            request("initialize", {{"processId", nullptr}, {"rootUri", root_uri}, {"capabilities", json::object()}});
        notify("initialized", json::object());
        return r.value("result", json());
    }

    void open(const std::string& uri, const std::string& text)
    {
        notify("textDocument/didOpen",
            {{"textDocument", {{"uri", uri}, {"languageId", "hot"}, {"version", 1}, {"text", text}}}});
    }
    void change(const std::string& uri, int version, const std::string& text)
    {
        notify("textDocument/didChange",
            {{"textDocument", {{"uri", uri}, {"version", version}}},
                {"contentChanges", json::array({{{"text", text}}})}});
    }

    // shutdown and exit. Gives the exit code of the server.
    int stop()
    {
        if (stopped_)
            return exit_code_;
        stopped_ = true;
        request("shutdown", nullptr, 30000);
        notify("exit", nullptr);
        close_input();
        server_.join();
        reader_.join();
        ls_close_fd(to_server_[0]);
        ls_close_fd(from_server_[0]);
        return exit_code_;
    }

private:
    void send(const json& m)
    {
        std::lock_guard<std::mutex> lock(write_mutex_);
        if (to_server_[1] >= 0)
            hot::ls::write_message(to_server_[1], m.dump());
    }
    json wait(const std::function<bool(const json&)>& match, int timeout_ms)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;)
        {
            for (auto it = messages_.begin(); it != messages_.end(); ++it)
                if (match(*it))
                {
                    json m = std::move(*it);
                    messages_.erase(it);
                    return m;
                }
            if (eof_ || cv_.wait_until(lock, deadline) == std::cv_status::timeout)
            {
                for (auto it = messages_.begin(); it != messages_.end(); ++it)
                    if (match(*it))
                    {
                        json m = std::move(*it);
                        messages_.erase(it);
                        return m;
                    }
                // No match. The messages that came are the clue (for example a URI of another form).
                std::fprintf(stderr, "ls_client: no match in %zu messages\n", messages_.size());
                size_t shown = 0;
                for (const json& m : messages_)
                    if (shown++ < 12)
                        std::fprintf(stderr, "  %s\n", m.dump().substr(0, 400).c_str());
                return nullptr;
            }
        }
    }

    int to_server_[2] = {-1, -1}, from_server_[2] = {-1, -1};
    std::thread server_, reader_;
    std::mutex mutex_, write_mutex_;
    std::condition_variable cv_;
    std::deque<json> messages_;
    bool eof_ = false, stopped_ = false;
    int next_id_ = 1;
    int exit_code_ = -1;
};

} // namespace ls_test
