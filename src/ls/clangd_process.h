// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// A clangd child process with an LSP connection over two pipes.
#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <algorithm>
#include <functional>
#include <future>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hot::ls
{

class ClangdProcess
{
public:
    // Gets each notification from clangd. It runs on the reader thread.
    using Handler = std::function<void(const nlohmann::json&)>;

    ClangdProcess() = default;
    ~ClangdProcess();
    ClangdProcess(const ClangdProcess&) = delete;
    ClangdProcess& operator=(const ClangdProcess&) = delete;

    // Starts "path" with "args". The stderr of clangd goes to "log" (empty: /dev/null).
    bool start(
        const std::string& path, const std::vector<std::string>& args, const std::string& log, Handler on_notification);
#ifdef _WIN32
    bool running() const { return !closed_ && process_ != nullptr; }
#else
    bool running() const { return !closed_ && pid_ > 0; }
#endif

    // Sends a request and waits for the response. The result is the full response message
    // ("result" or "error"), or null when clangd does not answer in time or stopped.
    // Set before start. The request calls it about every 20 ms while it waits. It may throw to end the wait.
    // It runs on each thread that waits, so it must check the thread itself.
    std::function<void()> wait_poll;
    // Set before start. The reader thread calls it one time when clangd ends and stop() did not cause it.
    // The process stays until stop() reaps it.
    std::function<void()> on_exit;
    // With "cancel": when the flag turns true, the request sends "$/cancelRequest" once and keeps waiting for the
    // response, so the document of the request is free when the call returns. "wake_cancel" ends the wait of the poll.
    // "written" is set when the request is on the pipe: a later message cannot overtake it.
    nlohmann::json request(const std::string& method, nlohmann::json params, int timeout_ms = 60000,
        const std::atomic<bool>* cancel = nullptr, std::promise<void>* written = nullptr);
    void wake_cancel();
    void notify(const std::string& method, nlohmann::json params);

    // Each "uri" of a message from clangd that is "from" becomes "to". The generated unit of a document
    // can have its shell in a header (Server::send_generated): a place in the header is a place in the unit.
    // With "drop_diagnostics" the publishDiagnostics of the uri "from" never reach the server.
    void set_uri_alias(const std::string& from, const std::string& to, bool drop_diagnostics = false);
    void clear_uri_alias(const std::string& from);

    // Sends "shutdown" and "exit", then waits for the process. It kills a process that hangs.
    void stop();

private:
    void reader_loop();
    bool send(const nlohmann::json& msg);

#ifdef _WIN32
    void* process_ = nullptr; // the process HANDLE
#else
    int pid_ = -1;
#endif
    int to_ = -1, from_ = -1;
    std::thread reader_;
    std::mutex write_mutex_, mutex_, alias_mutex_;
    std::map<std::string, std::string> uri_alias_;
    std::set<std::string> quiet_uris_;
    std::condition_variable cv_;
    std::map<int64_t, nlohmann::json> responses_;
    std::set<int64_t> abandoned_; // the ids of requests that timed out: a late response is dropped
    std::atomic<int64_t> next_id_{1};
    std::atomic<bool> closed_{false};
    std::atomic<bool> stopping_{false};
    Handler on_notification_;
};

// Removes the duplicate entries and the entries with an internal uri from the "result" list of a response.
void filter_list_response(const std::string& method, nlohmann::json& response);

} // namespace hot::ls
