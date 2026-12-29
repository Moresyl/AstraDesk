#pragma once

#include "core/json.h"
#include "core/process.h"

#include <deque>

namespace astra::seat {

class ExecJobs {
public:
    static constexpr size_t kMaxActive = 16;
    static constexpr size_t kMaxJobs = 32;
    static constexpr size_t kStreamLimit = 2u << 20;

    ~ExecJobs();
    Json Start(const std::wstring& commandLine, const std::wstring& cwd, std::string* error);
    Json Read(const std::string& id, int waitMs, int maxBytes);
    bool Cancel(const std::string& id);
    Json List();
    void CancelAll();

private:
    struct Job;
    std::shared_ptr<Job> Find(const std::string& id);
    std::mutex mu_;
    std::deque<std::shared_ptr<Job>> jobs_;
};

}  // namespace astra::seat
