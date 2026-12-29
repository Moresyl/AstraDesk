#include "seat/jobs.h"

#include "core/i18n.h"

#include <condition_variable>

namespace astra::seat {

namespace {

// Return complete UTF-8 characters. Keep a partial final character until
// the next pipe read, or sanitize it on EOF when no more bytes can arrive.
size_t ChunkSize(std::string_view data, size_t limit, bool eof) {
    const size_t n = std::min(data.size(), limit);
    if (!n || (eof && n == data.size())) return n;
    size_t i = n - 1;
    while (i && n - i < 4 && (data[i] & 0xc0) == 0x80) --i;
    const auto lead = static_cast<unsigned char>(data[i]);
    const size_t width = lead >= 0xf0 && lead <= 0xf4 ? 4 :
                         lead >= 0xe0 && lead < 0xf0 ? 3 :
                         lead >= 0xc2 && lead < 0xe0 ? 2 : 1;
    return n - i < width ? i : n;
}

std::string Take(std::string& stream, size_t limit, bool eof) {
    const auto n = ChunkSize(stream, limit, eof);
    auto text = SanitizeUtf8(std::string_view(stream).substr(0, n));
    if (n == stream.size()) std::string().swap(stream);
    else stream.erase(0, n);
    return text;
}

}  // namespace

struct ExecJobs::Job {
    const std::string id = RandomHex(12);
    const uint64_t startedAt = NowMs();
    DWORD pid = 0;
    std::string command;
    std::mutex mu;
    std::condition_variable cv;
    std::string out, err;
    bool running = true;
    bool cancelled = false;
    bool truncated = false;
    DWORD exitCode = STILL_ACTIVE;
    uint64_t elapsed = 0;
    // Destroyed first. Joining here keeps all data used by the worker alive.
    std::jthread worker;

    void ReapLocked() {
        if (!running && worker.joinable()) worker.join();
    }

    void Append(bool isError, std::string_view bytes) {
        std::lock_guard lock(mu);
        auto& stream = isError ? err : out;
        const auto count = std::min(kStreamLimit - stream.size(), bytes.size());
        stream.append(bytes.data(), count);
        truncated |= count != bytes.size();
        cv.notify_all();
    }

    void Run(std::stop_token stop, std::unique_ptr<proc::CapturedChild> child) {
        proc::CaptureResult result;
        try {
            result = child->Wait(INFINITE, stop, [this](bool stream, std::string_view bytes) { Append(stream, bytes); });
        } catch (...) {
            child.reset();
            result.exitCode = 1;
            result.elapsedMs = NowMs() - startedAt;
            result.truncated = true;
        }
        std::lock_guard lock(mu);
        cancelled |= result.cancelled;
        elapsed = result.elapsedMs;
        truncated |= result.truncated;
        exitCode = result.exitCode;
        running = false;
        cv.notify_all();
    }
};

ExecJobs::~ExecJobs() { CancelAll(); }

Json ExecJobs::Start(const std::wstring& commandLine, const std::wstring& cwd, std::string* error) {
    std::lock_guard lock(mu_);
    size_t active = 0;
    auto oldestDone = jobs_.end();
    for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
        std::lock_guard hold((*it)->mu);
        (*it)->ReapLocked();
        if ((*it)->running) ++active;
        else if (oldestDone == jobs_.end()) oldestDone = it;
    }
    if (active >= kMaxActive) {
        if (error) *error = i18n::Tr("err.jobLimit");
        return {};
    }

    auto job = std::make_shared<Job>();
    auto child = std::make_unique<proc::CapturedChild>();
    if (!child->Start(commandLine, cwd, false, error)) return {};
    job->pid = child->Pid();
    job->command = WideToUtf8(commandLine);
    job->worker = std::jthread([ptr = job.get(), child = std::move(child)](std::stop_token stop) mutable {
        ptr->Run(stop, std::move(child));
    });
    if (jobs_.size() >= kMaxJobs && oldestDone != jobs_.end()) jobs_.erase(oldestDone);
    jobs_.push_back(job);
    return Json{{"id", job->id}, {"pid", static_cast<int64_t>(job->pid)}, {"command", job->command}};
}

std::shared_ptr<ExecJobs::Job> ExecJobs::Find(const std::string& id) {
    std::lock_guard lock(mu_);
    for (const auto& job : jobs_) {
        if (job->id == id) return job;
    }
    return {};
}

Json ExecJobs::Read(const std::string& id, int waitMs, int maxBytes) {
    auto job = Find(id);
    if (!job) return {};
    const auto limit = static_cast<size_t>(std::clamp(maxBytes, 4, static_cast<int>(kStreamLimit)));
    std::unique_lock lock(job->mu);
    job->cv.wait_for(lock, std::chrono::milliseconds(std::clamp(waitMs, 0, 60000)), [&] {
        return !job->running || ChunkSize(job->out, limit, false) || ChunkSize(job->err, limit, false);
    });
    job->ReapLocked();
    Json result = Json::object();
    result["id"] = id;
    result["running"] = job->running;
    result["cancelled"] = job->cancelled;
    result["truncated"] = job->truncated;
    result["exitCode"] = static_cast<int64_t>(job->exitCode);
    result["elapsedMs"] = static_cast<int64_t>(job->running ? NowMs() - job->startedAt : job->elapsed);
    result["output"] = Take(job->out, limit, !job->running);
    result["error"] = Take(job->err, limit, !job->running);
    result["hasMore"] = !job->out.empty() || !job->err.empty();
    return result;
}

bool ExecJobs::Cancel(const std::string& id) {
    auto job = Find(id);
    if (!job) return false;
    std::lock_guard lock(job->mu);
    if (job->running) {
        job->cancelled = true;
        job->worker.request_stop();
    }
    return true;
}

Json ExecJobs::List() {
    std::lock_guard lock(mu_);
    Json arr = Json::array();
    for (const auto& job : jobs_) {
        std::lock_guard hold(job->mu);
        job->ReapLocked();
        arr.push(Json{{"id", job->id}, {"command", job->command}, {"pid", static_cast<int64_t>(job->pid)},
                      {"running", job->running}, {"cancelled", job->cancelled}, {"truncated", job->truncated},
                      {"exitCode", static_cast<int64_t>(job->exitCode)},
                      {"startedAt", static_cast<int64_t>(job->startedAt)}});
    }
    return arr;
}

void ExecJobs::CancelAll() {
    std::deque<std::shared_ptr<Job>> snapshot;
    {
        std::lock_guard lock(mu_);
        snapshot.swap(jobs_);
    }
    for (const auto& job : snapshot) {
        std::lock_guard lock(job->mu);
        if (job->running) job->worker.request_stop();
    }
    // Destruction joins after all workers have received the stop request.
}

}  // namespace astra::seat
