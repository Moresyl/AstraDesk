#include "cli/cli.h"

#include "core/console.h"
#include "core/i18n.h"
#include "core/log.h"
#include "core/pipe.h"
#include "core/preconditions.h"
#include "core/process.h"
#include "core/settings.h"
#include "core/setup.h"
#include "mcp/clients.h"
#include "mcp/guidance.h"
#include "seat/launcher.h"
#include "seat/pixels.h"
#include "seat/input.h"
#include "seat/desktop.h"
#include "seat/element_actions.h"

#include <shellapi.h>

namespace astra::cli {

namespace {

using Args = std::vector<std::wstring>;

std::string U(const std::wstring& w) { return WideToUtf8(w); }

bool IsFlag(const std::wstring& a) { return a.size() >= 2 && a[0] == L'-'; }

// Finds "--name" and returns the following value, or the inline "--name=value".
bool OptValue(const Args& args, size_t& i, const std::wstring& arg, std::wstring& out) {
    const std::wstring prefix = arg + L"=";
    if (arg.rfind(L"--", 0) != 0) return false;
    if (args[i] == arg) {
        if (i + 1 >= args.size()) return false;
        out = args[++i];
        return true;
    }
    if (args[i].rfind(prefix, 0) == 0) {
        out = args[i].substr(prefix.size());
        return true;
    }
    return false;
}

int ParseInt(const std::wstring& s, int def) {
    try {
        return std::stoi(s);
    } catch (...) {
        return def;
    }
}

struct Ctx {
    std::string channel = "main";
    std::string agent = "cli";
    std::string token;
    bool json = false;
    bool quiet = false;
};

Json Request(const std::string& op, Ctx ctx) {
    Json j = Json::object();
    j["op"] = op;
    if (!ctx.agent.empty()) j["agent"] = ctx.agent;
    if (!ctx.token.empty()) j["token"] = ctx.token;
    return j;
}

int Fail(const std::string& message, int code = 1) {
    con::ErrLine(message);
    return code;
}

int PrintResult(const Json& resp, Ctx ctx, int okCode = 0) {
    if (ctx.json) {
        con::OutLine(resp.dump(-1));
        return IsOk(resp) ? okCode : 1;
    }
    if (!IsOk(resp)) return Fail(ErrorOf(resp), 1);
    if (!ctx.quiet) {
        const Json* res = resp.find("result");
        if (res && res->isObject() && !res->empty()) con::OutLine(res->dump(2));
        else if (res && !res->isNull() && !res->isObject()) con::OutLine(res->dump(-1));
    }
    return okCode;
}

void PrintStatus(const Json& st, Ctx ctx) {
    if (ctx.json) {
        con::OutLine(st.dump(2));
        return;
    }
    auto kv = [](const char* key, const std::string& value) {
        con::OutLine(std::string(i18n::Tr(key)) + ": " + value);
    };
    kv("f.state", st.str("stateLabel", st.str("state")) + (st.str("message").empty() ? "" : " — " + st.str("message")));
    std::string host = i18n::Tr(!st.boolVal("lockStateKnown") ? "v.lockUnknown" :
                                st.boolVal("hostLocked") ? "v.locked" : "v.unlocked");
    if (st.boolVal("sleepInhibited")) host += std::string(" · ") + i18n::Tr("v.keepAwake");
    kv("f.host", host);
    if (st.boolVal("seatReady")) kv("f.seatDesktop", i18n::Tr(("seatDesktop." + st.str("seatDesktop", "unknown")).c_str()));
    if (const auto* probe = st.find("captureProbe")) {
        const auto details = probe->boolVal("ok") ? std::format("{} · {} ms", probe->str("method"), probe->intVal("elapsedMs"))
                                                  : probe->str("errorCode");
        kv("f.captureProbe", details);
    }
    kv("f.channel", st.str("channel"));
    kv("f.daemonPid", std::to_string(st.intVal("daemonPid", 0)));
    kv("f.session", st.intVal("sessionId", 0) ? std::to_string(st.intVal("sessionId", 0)) : i18n::Tr("v.none"));
    kv("f.hostPid", st.intVal("hostPid", 0) ? std::to_string(st.intVal("hostPid", 0)) : i18n::Tr("v.none"));
    const Json* viewer = st.find("viewer");
    kv("f.viewer", i18n::Tr(viewer && viewer->intVal("state") < 0 ? "v.unknown" :
                            viewer && viewer->boolVal("connected") ? "v.connected" : "v.disconnected"));
    if (st.contains("disconnectCount")) kv("f.disconnects", std::to_string(st.intVal("disconnectCount")));
    const Json* disp = st.find("display");
    kv("f.display", disp ? disp->str("summary") : std::string());
    kv("f.lease", [&] {
        const Json* l = st.find("lease");
        if (l && l->boolVal("held"))
            return i18n::Fmt("v.leaseHeld", l->str("agent"), l->intVal("remainingSeconds", 0));
        return std::string(i18n::Tr("v.leaseFree"));
    }());
    kv("f.control", st.boolVal("control") ? i18n::Tr("v.enabled") : i18n::Tr("v.disabled"));
    kv("f.guard", [&] {
        const Json* g = st.find("guard");
        if (g && g->boolVal("installed"))
            return i18n::Fmt("v.guard", g->intVal("patchedImports", 0), g->intVal("suppressed", 0),
                             g->intVal("forwarded", 0));
        return std::string(i18n::Tr("v.guardOff"));
    }());
    kv("f.user", st.str("user"));
    kv("f.elevated", st.boolVal("elevated") ? i18n::Tr("v.yes") : i18n::Tr("v.no"));
    kv("f.log", st.str("logPath"));
    kv("f.stateDir", st.str("stateDir"));
}

void PrintDoctor(const Json& report, Ctx ctx) {
    if (ctx.json) {
        con::OutLine(report.dump(2));
        return;
    }
    if (const Json* checks = report.arrayAt("checks")) {
        for (const Json& c : checks->asArray()) {
            const std::string level = c.str("state", "pass");
            const std::string line = (level == "fail"   ? i18n::Fmt("doctor.line.fail", c.str("name"), c.str("detail"))
                                      : level == "warn" ? i18n::Fmt("doctor.line.warn", c.str("name"), c.str("detail"))
                                                        : i18n::Fmt("doctor.line.ok", c.str("name"), c.str("detail")));
            con::OutLine(line);
            if (level != "pass" && !c.str("fix").empty()) con::OutLine(i18n::Fmt("doctor.line.fix", c.str("fix")));
        }
    }
    if (report.boolVal("ok")) {
        con::OutLine(i18n::Tr("doctor.ok"));
    } else {
        con::OutLine(i18n::Fmt("doctor.issues", report.intVal("failures", 0)));
    }
}

// ---------------------------------------------------------------- subcommands

int CmdStatus(const Args& args, Ctx ctx) {
    if (!args.empty() && (args.size() != 1 || args.front() != L"--probe"))
        return Fail(i18n::Fmt("err.badArg", "status"), 2);
    const bool probe = !args.empty();
    Json r = PipeClient::CallControl(ctx.channel, Json{{"op", "status"}, {"probeCapture", probe}}, probe ? 7500 : 5000);
    if (!IsOk(r)) return Fail(ErrorOf(r));
    const Json* st = r.find("result");
    if (!st) return Fail(ErrorOf(r));
    PrintStatus(*st, ctx);
    return 0;
}

int CmdStart(const Args& args, Ctx& ctx) {
    Json req = Request("seat.start", ctx);
    for (size_t i = 0; i < args.size(); ++i) {
        std::wstring v;
        if (OptValue(args, i, L"--width", v)) req["width"] = ParseInt(v, 1920);
        else if (OptValue(args, i, L"--height", v)) req["height"] = ParseInt(v, 1080);
        else if (OptValue(args, i, L"--scale", v)) req["scale"] = ParseInt(v, 100);
        else if (OptValue(args, i, L"--timeout", v)) req["timeoutMs"] = ParseInt(v, 120000);
        else if (args[i] == L"--prompt") req["prompt"] = true;
        else if (args[i] == L"--reuse") req["reuseExisting"] = true;
        else if (args[i] == L"--fresh") req["reuseExisting"] = false;
        else if (args[i] == L"--json") ctx.json = true;
    }
    Json r = PipeClient::CallControl(ctx.channel, req, TimeoutsFor(req).clientMs);
    if (ctx.json) {
        con::OutLine(r.dump(-1));
        return IsOk(r) ? 0 : 1;
    }
    if (!IsOk(r)) {
        if (const Json* res = r.find("result"); res && res->isObject() && res->contains("state")) PrintStatus(*res, ctx);
        return Fail(ErrorOf(r));
    }
    const Json* res = r.find("result");
    if (res) PrintStatus(*res, ctx);
    return 0;
}

int CmdStop(const Args& args, Ctx ctx) {
    bool kill = false;
    bool json = ctx.json;
    for (const auto& a : args) {
        if (a == L"--kill") kill = true;
        if (a == L"--json") json = true;
    }
    const auto req = Request(kill ? "seat.kill" : "seat.stop", ctx);
    Json r = PipeClient::CallControl(ctx.channel, req, TimeoutsFor(req).clientMs);
    if (json) {
        con::OutLine(r.dump(-1));
        return IsOk(r) ? 0 : 1;
    }
    if (!IsOk(r)) return Fail(ErrorOf(r));
    con::OutLine(i18n::Tr("toast.seatStopped"));
    return 0;
}

int CmdSimpleOp(const std::string& op, const Json& extra, Ctx ctx, const char* okKey = nullptr) {
    Json req = Request(op, ctx);
    for (const auto& [k, v] : extra.asObject()) req[k] = v;
    Json r = PipeClient::CallControl(ctx.channel, req, TimeoutsFor(req).clientMs);
    if (okKey && IsOk(r) && !ctx.json && !ctx.quiet) {
        con::OutLine(i18n::Tr(okKey));
        return 0;
    }
    return PrintResult(r, ctx);
}

int CmdDisplay(const Args& args, Ctx& ctx) {
    Json req = Request("display.set", ctx);
    bool any = false;
    for (size_t i = 0; i < args.size(); ++i) {
        std::wstring v;
        if (OptValue(args, i, L"--width", v)) { req["width"] = ParseInt(v, 0); any = true; }
        else if (OptValue(args, i, L"--height", v)) { req["height"] = ParseInt(v, 0); any = true; }
        else if (OptValue(args, i, L"--scale", v)) { req["scale"] = ParseInt(v, 0); any = true; }
        else if (args[i] == L"--reset") { req["reset"] = true; any = true; }
        else if (args[i] == L"--no-persist") req["persist"] = false;
        else if (args[i] == L"--json") ctx.json = true;
    }
    if (!any) {
        Json r = PipeClient::CallControl(ctx.channel, Json{{"op", "display.get"}}, 5000);
        if (ctx.json) {
            con::OutLine(r.dump(-1));
            return IsOk(r) ? 0 : 1;
        }
        if (!IsOk(r)) return Fail(ErrorOf(r));
        const Json* res = r.find("result");
        if (res) {
            const Json* disp = res->find("display");
            const Json* target = disp && disp->isObject() ? disp : res;
            con::OutLine(target->str("summary", i18n::Fmt("display.summary", target->intVal("width", 0),
                                                          target->intVal("height", 0), target->intVal("scale", 0))));
        }
        return 0;
    }
    Json r = PipeClient::CallControl(ctx.channel, req, TimeoutsFor(req).clientMs);
    if (ctx.json) {
        con::OutLine(r.dump(-1));
        return IsOk(r) ? 0 : 1;
    }
    if (!IsOk(r)) {
        if (const Json* res = r.find("result"); res && res->isObject() && res->contains("summary"))
            con::ErrLine(res->str("summary"));
        return Fail(ErrorOf(r));
    }
    const Json* res = r.find("result");
    if (res) con::OutLine(res->str("summary"));
    return 0;
}

int CmdScreenshot(const Args& args, Ctx& ctx) {
    Json req = Request("screenshot", ctx);
    for (size_t i = 0; i < args.size(); ++i) {
        std::wstring v;
        if (OptValue(args, i, L"--out", v)) req["path"] = U(v);
        else if (OptValue(args, i, L"--format", v)) req["format"] = U(v);
        else if (OptValue(args, i, L"--quality", v)) req["quality"] = ParseInt(v, 90);
        else if (OptValue(args, i, L"--max-width", v)) req["maxWidth"] = ParseInt(v, 0);
        else if (args[i] == L"--inline") req["inline"] = true;
        else if (OptValue(args, i, L"--if-frame", v)) {
            req["ifFrame"] = U(v);
            req["inline"] = true;
        } else if (OptValue(args, i, L"--wait-change", v)) {
            const auto n = Json::parse(U(v));
            if (!n || !n->isInt() || n->asInt() < 0 || n->asInt() > 10000)
                return Fail(i18n::Fmt("err.badArg", "wait-change"), 2);
            req["waitMs"] = *n;
        } else if (args[i] == L"--region") {
            if (args.size() - i < 5) return Fail(i18n::Fmt("err.badArg", "region"), 2);
            for (const char* key : {"x", "y", "width", "height"}) {
                const auto& value = args[++i];
                wchar_t* end = nullptr;
                const long n = std::wcstol(value.c_str(), &end, 10);
                if (*end || value.empty() || n < 0 || n > 16384) return Fail(i18n::Fmt("err.badArg", key), 2);
                req["region"][key] = n;
            }
        }
        else if (args[i] == L"--no-cursor") req["cursor"] = false;
        else if (args[i] == L"--no-gdi") req["allowGdi"] = false;
        else if (args[i] == L"--json") ctx.json = true;
        else return Fail(i18n::Fmt("err.badArg", U(args[i])), 2);
    }
    if ((req.contains("ifFrame") && (req.str("ifFrame").empty() || req.contains("path"))) ||
        (req.intVal("waitMs") > 0 && !req.contains("ifFrame")))
        return Fail(i18n::Fmt("err.badArg", "if-frame"), 2);
    Json r = PipeClient::CallControl(ctx.channel, req, TimeoutsFor(req).clientMs);
    if (ctx.json) {
        con::OutLine(r.dump(-1));
        return IsOk(r) ? 0 : 1;
    }
    if (!IsOk(r)) return Fail(ErrorOf(r));
    const Json* res = r.find("result");
    if (!res) return 0;
    if (res->boolVal("unchanged")) con::OutLine(res->dump());
    else if (res->contains("data")) con::OutLine(res->str("data"));
    else if (res->contains("path")) con::OutLine(res->str("path"));
    else con::OutLine(i18n::Fmt("display.summary", res->intVal("width", 0), res->intVal("height", 0), 100));
    return 0;
}

int CmdPixels(const Args& args, Ctx ctx) {
    Json req = Json::object();
    Json points = Json::array();
    bool check = false;
    const auto invalid = [] { return Fail(i18n::Fmt("err.badArg", "pixels"), 2); };
    const auto number = [](const std::wstring& text) -> int {
        if (text.empty() || text.find_first_not_of(L"0123456789") != std::wstring::npos) return -1;
        return ParseInt(text, -1);
    };
    for (size_t i = 0; i < args.size(); ++i) {
        std::wstring v;
        if (OptValue(args, i, L"--rgb", v)) {
            if (points.empty() || points.asArray().back().contains("rgb")) return invalid();
            points.asArray().back()["rgb"] = U(v);
        } else if (OptValue(args, i, L"--tolerance", v)) req["tolerance"] = number(v);
        else if (OptValue(args, i, L"--wait", v)) req["waitMs"] = number(v);
        else if (args[i] == L"--no-gdi") req["allowGdi"] = false;
        else if (args[i] == L"--check") check = true;
        else {
            if (i + 1 == args.size() || points.size() == 64) return invalid();
            points.push(Json{{"x", number(args[i])}, {"y", number(args[i + 1])}});
            ++i;
        }
    }
    req["points"] = std::move(points);
    if (!capture::PixelBatch::Parse(req)) return invalid();
    if (check) return PrintResult(MakeOk(std::move(req)), ctx);
    return CmdSimpleOp("pixels", req, ctx);
}

int CmdSequence(const Args& args, Ctx ctx) {
    std::wstring path;
    bool check = false;
    Json req = Request("input.sequence", ctx);
    for (size_t i = 0; i < args.size(); ++i) {
        std::wstring value;
        const bool pid = OptValue(args, i, L"--pid", value);
        if (pid || OptValue(args, i, L"--hwnd", value)) {
            if (value.empty() || value.find_first_not_of(L"0123456789") != std::wstring::npos)
                return Fail(i18n::Fmt("err.badArg", "pid/hwnd"), 2);
            const auto id = Json::parse(U(value));
            if (!id || !id->isInt() || id->asInt() < 1) return Fail(i18n::Fmt("err.badArg", "pid/hwnd"), 2);
            req[pid ? "expectedPid" : "expectedHwnd"] = *id;
        } else if (args[i] == L"--json") ctx.json = true;
        else if (args[i] == L"--check") check = true;
        else if (path.empty() && !IsFlag(args[i])) path = args[i];
        else return Fail(i18n::Fmt("err.badArg", "sequence"), 2);
    }
    std::error_code ec;
    std::string text;
    if (path.empty() || std::filesystem::file_size(path, ec) > 256 * 1024 || ec || !ReadFileText(path, text))
        return Fail(i18n::Fmt("err.badArg", "actions.json (max 256 KiB)"), 2);
    auto actions = Json::parse(text);
    if (!actions || !actions->isArray()) return Fail(i18n::Fmt("err.badArg", "actions.json"), 2);
    req["actions"] = std::move(*actions);
    const auto valid = input::RunSequence(req, {});
    if (check || !IsOk(valid)) return PrintResult(valid, ctx);
    return CmdSimpleOp("input.sequence", req, ctx);
}

int CmdInput(const std::string& op, const Args& args, Ctx& ctx) {
    Json req = Request(op, ctx);
    std::vector<std::wstring> pos;
    for (size_t i = 0; i < args.size(); ++i) {
        std::wstring v;
        if (op == "input.text" && args[i] == L"--") {
            pos.insert(pos.end(), args.begin() + i + 1, args.end());
            break;
        }
        if (OptValue(args, i, L"--button", v)) req["button"] = U(v);
        else if (OptValue(args, i, L"--count", v)) req["count"] = ParseInt(v, 1);
        else if (OptValue(args, i, L"--duration", v)) req["durationMs"] = ParseInt(v, 400);
        else if (OptValue(args, i, L"--dx", v)) req["dx"] = ParseInt(v, 0);
        else if (OptValue(args, i, L"--dy", v)) req["dy"] = ParseInt(v, 1);
        else if (OptValue(args, i, L"--amount", v)) req["amount"] = ParseInt(v, 1);
        else if (args[i] == L"--json") ctx.json = true;
        else if (op == "input.move" && args[i] == L"--by") req["relative"] = true;
        else if (op == "input.text" || !IsFlag(args[i]) || (args[i].size() > 1 && iswdigit(args[i][1]))) pos.push_back(args[i]);
    }
    if ((op == "input.move" || op == "input.click") && pos.size() != 2)
        return Fail(i18n::Fmt("err.badArg", "x y"), 2);
    if ((op == "input.up" || op == "input.down") && !pos.empty() && pos.size() != 2)
        return Fail(i18n::Fmt("err.badArg", "x y"), 2);
    if (op == "input.drag" && pos.size() != 4)
        return Fail(i18n::Fmt("err.badArg", "fromX fromY toX toY"), 2);
    if (op == "input.click" || op == "input.move" || op == "input.drag" || op == "input.down" ||
        op == "input.up" || op == "input.scroll") {
        for (const auto& value : pos) {
            const size_t start = !value.empty() && value[0] == L'-' ? 1 : 0;
            if (value.size() <= start || value.find_first_not_of(L"0123456789", start) != std::wstring::npos ||
                ParseInt(value, INT_MAX) == INT_MAX) return Fail(i18n::Fmt("err.badArg", "coordinates"), 2);
        }
    }
    auto num = [&](size_t idx, int def) { return idx < pos.size() ? ParseInt(pos[idx], def) : def; };
    if (op == "input.move" || op == "input.click" || ((op == "input.up" || op == "input.down") && !pos.empty())) {
        req["x"] = num(0, 0);
        req["y"] = num(1, 0);
    } else if (op == "input.drag") {
        req["fromX"] = num(0, 0);
        req["fromY"] = num(1, 0);
        req["toX"] = num(2, 0);
        req["toY"] = num(3, 0);
    } else if (op == "input.scroll") {
        if (!pos.empty()) req["dy"] = num(0, 1);
        else if (!req.contains("dx") && !req.contains("dy")) req["dy"] = 1;
    } else if (op == "input.key") {
        if (pos.empty()) return Fail(i18n::Fmt("err.badArg", "key"), 2);
        req["chord"] = U(pos[0]);
    } else if (op == "input.text") {
        std::wstring text;
        for (size_t i = 0; i < pos.size(); ++i) text += (i ? L" " : L"") + pos[i];
        req["text"] = U(text);
    } else if (op == "input.keydown" || op == "input.keyup") {
        if (pos.empty()) return Fail(i18n::Fmt("err.badArg", "key"), 2);
        req["key"] = U(pos[0]);
    }
    return CmdSimpleOp(op, req, ctx);
}

int CmdRun(const Args& args, Ctx& ctx) {
    Json req = Request("run", ctx);
    std::wstring command;
    for (size_t i = 0; i < args.size(); ++i) {
        std::wstring v;
        if (OptValue(args, i, L"--cwd", v)) req["cwd"] = U(v);
        else if (OptValue(args, i, L"--timeout", v)) req["timeoutMs"] = ParseInt(v, 60000);
        else if (args[i] == L"--shell") req["shell"] = true;
        else if (args[i] == L"--json") ctx.json = true;
        else if (!IsFlag(args[i])) command += (command.empty() ? L"" : L" ") + args[i];
    }
    if (command.empty()) return Fail(i18n::Fmt("err.badArg", "command"), 2);
    req["command"] = U(command);
    Json r = PipeClient::CallControl(ctx.channel, req, TimeoutsFor(req).clientMs);
    if (ctx.json) {
        con::OutLine(r.dump(-1));
        return IsOk(r) && r.find("result") && r.find("result")->intVal("exitCode", 0) == 0 ? 0 : 1;
    }
    if (!IsOk(r)) return Fail(ErrorOf(r));
    const Json* res = r.find("result");
    if (!res) return 0;
    const std::string out = res->str("output");
    if (!out.empty()) con::Out(out);
    const std::string err = res->str("error");
    if (!err.empty()) con::Err(err);
    const int code = static_cast<int>(res->intVal("exitCode", 0));
    return res->boolVal("timedOut") ? 124 : code;
}

int CmdExec(const Args& args, Ctx& ctx) {
    if (args.empty()) return Fail(i18n::Tr("err.badArg") + std::string("exec"), 2);
    const std::wstring& sub = args[0];
    Args rest(args.begin() + 1, args.end());
    if (sub == L"start") {
        Json req = Request("exec.start", ctx);
        std::wstring command;
        for (size_t i = 0; i < rest.size(); ++i) {
            std::wstring v;
            if (OptValue(rest, i, L"--cwd", v)) req["cwd"] = U(v);
            else if (rest[i] == L"--no-shell") req["shell"] = false;
            else if (rest[i] == L"--json") ctx.json = true;
            else if (!IsFlag(rest[i])) command += (command.empty() ? L"" : L" ") + rest[i];
        }
        if (command.empty()) return Fail(i18n::Fmt("err.badArg", "command"), 2);
        req["command"] = U(command);
        return CmdSimpleOp("exec.start", req, ctx);
    }
    Json req = Request("exec." + U(sub), ctx);
    for (size_t i = 0; i < rest.size(); ++i) {
        std::wstring v;
        if (OptValue(rest, i, L"--wait", v)) req["waitMs"] = ParseInt(v, 0);
        else if (OptValue(rest, i, L"--max-bytes", v)) req["maxBytes"] = ParseInt(v, 65536);
        else if (rest[i] == L"--json") ctx.json = true;
        else if (!IsFlag(rest[i]) && !req.contains("id")) req["id"] = U(rest[i]);
    }
    return CmdSimpleOp("exec." + U(sub), req, ctx);
}

int CmdPs(const Args& args, Ctx& ctx) {
    Json req = Request("ps.list", ctx);
    DWORD killPid = 0;
    for (size_t i = 0; i < args.size(); ++i) {
        std::wstring v;
        if (OptValue(args, i, L"--kill", v)) killPid = static_cast<DWORD>(ParseInt(v, 0));
        else if (args[i] == L"--json") ctx.json = true;
    }
    if (killPid) {
        Json k = Request("ps.kill", ctx);
        k["pid"] = static_cast<int64_t>(killPid);
        return CmdSimpleOp("ps.kill", k, ctx);
    }
    Json r = PipeClient::CallControl(ctx.channel, req, 30000);
    if (ctx.json) {
        con::OutLine(r.dump(-1));
        return IsOk(r) ? 0 : 1;
    }
    if (!IsOk(r)) return Fail(ErrorOf(r));
    const Json* res = r.find("result");
    const Json* procs = res ? res->arrayAt("processes") : nullptr;
    if (!procs) return 0;
    for (const Json& p : procs->asArray()) {
        con::OutLine(std::format("{:>6}  {:<28} {:>10}  {}", p.intVal("pid", 0), p.str("name"),
                                 p.intVal("workingSetBytes", 0) / (1024 * 1024), p.str("user")));
    }
    return 0;
}

int CmdDesktop(const std::string& sub, const Args& args, Ctx& ctx) {
    Json req = Request("desktop." + sub, ctx);
    const bool readingTree = sub == "elements" || sub == "inspect";
    const bool targeting = sub == "wait_element" || sub == "act";
    for (size_t i = 0; i < args.size(); ++i) {
        std::wstring v;
        const bool pid = OptValue(args, i, L"--pid", v);
        if (pid || OptValue(args, i, L"--hwnd", v)) {
            auto value = Json::parse(U(v));
            if (!value || !value->isInt() || value->asInt() < 1 || (pid && value->asInt() > MAXDWORD))
                return Fail(i18n::Fmt("err.badArg", "pid/hwnd"), 2);
            req[pid ? "pid" : "hwnd"] = *value;
        }
        else if ((targeting || readingTree) && OptValue(args, i, L"--max-nodes", v)) req["maxNodes"] = ParseInt(v, -1);
        else if ((targeting || readingTree) && OptValue(args, i, L"--depth", v)) req["maxDepth"] = ParseInt(v, -1);
        else if (targeting && OptValue(args, i, L"--name", v)) req["name"] = U(v);
        else if (targeting && OptValue(args, i, L"--id", v)) req["automationId"] = U(v);
        else if (targeting && OptValue(args, i, L"--kind", v)) req["kind"] = U(v);
        else if (readingTree && args[i] == L"--actions") req["includeActions"] = true;
        else if (sub == "inspect" && OptValue(args, i, L"--max-width", v)) req["maxWidth"] = ParseInt(v, -1);
        else if (sub == "inspect" && OptValue(args, i, L"--if-frame", v)) req["ifFrame"] = U(v);
        else if (sub == "act" && OptValue(args, i, L"--value", v)) req["value"] = U(v);
        else if (sub == "act" && OptValue(args, i, L"--direction", v)) req["direction"] = U(v);
        else if (sub == "act" && OptValue(args, i, L"--amount", v)) req["amount"] = U(v);
        else if (sub == "act" && OptValue(args, i, L"--number", v)) {
            const auto number = Json::parse(U(v));
            if (!number || !number->isNumber()) return Fail(i18n::Fmt("err.badArg", "number"), 2);
            req["number"] = *number;
        }
        else if ((sub == "act" || sub == "window") && !IsFlag(args[i]) && !req.contains("action"))
            req["action"] = U(args[i]);
        else if (sub == "window") {
            bool found = false;
            for (const auto* key : {"x", "y", "width", "height"}) {
                if (!OptValue(args, i, L"--" + Utf8ToWide(key), v)) continue;
                const auto value = Json::parse(U(v));
                if (!value || !value->isInt() || req.contains(key)) return Fail(i18n::Fmt("err.badArg", key), 2);
                req[key] = *value;
                found = true;
                break;
            }
            if (!found) return Fail(i18n::Fmt("err.badArg", sub), 2);
        }
        else if (sub == "windows" && OptValue(args, i, L"--query", v)) req["title"] = U(v);
        else if (sub == "wait_element" && OptValue(args, i, L"--timeout", v)) req["timeoutMs"] = ParseInt(v, -1);
        else if (sub == "wait_element" && (args[i] == L"--enabled" || args[i] == L"--disabled"))
            req["enabled"] = args[i] == L"--enabled";
        else if (targeting || readingTree) return Fail(i18n::Fmt("err.badArg", sub), 2);
        else if (sub == "wait" && OptValue(args, i, L"--timeout", v)) req["timeoutMs"] = ParseInt(v, 10000);
        else if (sub == "observe" && OptValue(args, i, L"--max-windows", v)) req["maxWindows"] = ParseInt(v, 100);
        else if (sub == "windows" && args[i] == L"--all") req["all"] = true;
        else if (sub == "observe" && args[i] == L"--no-windows") req["windows"] = false;
        else if (args[i] == L"--json") ctx.json = true;
        else if (sub != "observe" && !IsFlag(args[i]) && !req.contains("title")) req["title"] = U(args[i]);
        else return Fail(i18n::Fmt("err.badArg", sub), 2);
    }
    if ((sub == "window" || sub == "focus") && !desktop::ValidWindowAction(req, sub == "focus"))
        return Fail(i18n::Fmt("err.badArg", sub), 2);
    if ((sub == "wait" || sub == "windows") && req.contains("hwnd"))
        return Fail(i18n::Fmt("err.badArg", "hwnd"), 2);
    if (sub == "act" && !desktop::uia::ValidAction(req, true))
        return Fail(i18n::Fmt("err.badArg", "act"), 2);
    Json r = PipeClient::CallControl(ctx.channel, req, TimeoutsFor(req).clientMs);
    if (ctx.json) {
        con::OutLine(r.dump(-1));
        return IsOk(r) ? 0 : 1;
    }
    if (!IsOk(r)) return Fail(ErrorOf(r));
    const Json* res = r.find("result");
    if (!res) return 0;
    if (const Json* wins = res->arrayAt("windows")) {
        for (const Json& w : wins->asArray()) {
            const auto* rect = w.find("rect");
            if (!rect) rect = &w;
            con::OutLine(std::format("{}  [{},{} {}x{}]  pid {}  {}  {}", w.intVal("hwnd"), rect->intVal("x"),
                                     rect->intVal("y"), rect->intVal("width"), rect->intVal("height"), w.intVal("pid"),
                                     w.str("title"), w.str("className")));
        }
    } else {
        con::OutLine(res->dump(2));
    }
    return 0;
}

int CmdLease(const Args& args, Ctx& ctx) {
    const std::wstring action = args.empty() ? L"status" : args[0];
    Json req = Request("lease", ctx);
    req["action"] = U(action);
    for (size_t i = 1; i < args.size(); ++i) {
        std::wstring v;
        if (OptValue(args, i, L"--agent", v)) req["agent"] = U(v);
        else if (OptValue(args, i, L"--token", v)) req["token"] = U(v);
        else if (OptValue(args, i, L"--ttl", v)) req["ttlSeconds"] = ParseInt(v, 120);
        else if (OptValue(args, i, L"--wait", v)) req["waitMs"] = ParseInt(v, 0);
        else if (args[i] == L"--no-start") req["startSeat"] = false;
        else if (args[i] == L"--json") ctx.json = true;
    }
    Json r = PipeClient::CallControl(ctx.channel, req, 150000);
    if (ctx.json) {
        con::OutLine(r.dump(-1));
        if (!IsOk(r)) return 1;
        const Json* res = r.find("result");
        return res && res->contains("granted") && !res->boolVal("granted") ? 3 : 0;
    }
    if (!IsOk(r)) return Fail(ErrorOf(r));
    const Json* res = r.find("result");
    if (!res) return 0;
    if (res->contains("granted")) {
        if (res->boolVal("granted")) {
            con::OutLine(std::string("token: ") + res->str("token"));
            con::OutLine(std::format("ttl: {}s  remaining: {}s", res->intVal("ttlSeconds", 0),
                                     res->intVal("remainingSeconds", 0)));
            return 0;
        }
        return Fail(i18n::Fmt("err.leaseRequired", res->str("holder")), 3);
    }
    con::OutLine(res->dump(2));
    return 0;
}

int CmdMcpConfig(const Args& args, const Ctx& ctx) {
    bool readOnly = false;
    std::string target, only;
    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        std::wstring value;
        if (OptValue(args, i, L"--only", value)) {
            if (!only.empty() || value.empty()) return Fail(i18n::Fmt("err.badArg", "--only"), 2);
            only = U(value);
        } else if (a == L"--read-only") readOnly = true;
        else if (target.empty() && !IsFlag(a)) target = Lower(U(a));
        else return Fail(i18n::Fmt("err.badArg", "mcp-config"), 2);
    }
    if (target.empty()) target = "generic";
    auto snippet = mcp::ClientConfig(target, ctx.channel, ctx.agent == "cli" ? "" : ctx.agent, ctx.json, readOnly, only);
    if (!snippet) return Fail(i18n::Fmt("err.badArg", "mcp-config"), 2);
    con::OutLine(*snippet);
    return 0;
}

int CmdApps(Ctx ctx) {
    Json r = PipeClient::CallControl(ctx.channel, Json{{"op", "apps.status"}}, 8000);
    if (ctx.json) {
        con::OutLine(r.dump(-1));
        return IsOk(r) ? 0 : 1;
    }
    if (!IsOk(r)) return Fail(ErrorOf(r));
    const Json* res = r.find("result");
    if (res) con::OutLine(res->dump(2));
    return 0;
}

int CmdRendering(const Args& args, Ctx ctx) {
    const std::wstring sub = args.empty() ? L"status" : args[0];
    if (sub == L"restore") {
        return CmdSimpleOp("rendering.restore", Json::object(), ctx);
    }
    Json r = PipeClient::CallControl(ctx.channel, Json{{"op", "rendering.status"}}, 5000);
    if (ctx.json) {
        con::OutLine(r.dump(-1));
        return IsOk(r) ? 0 : 1;
    }
    if (!IsOk(r)) return Fail(ErrorOf(r));
    const Json* res = r.find("result");
    if (res) con::OutLine(res->dump(2));
    return 0;
}

int CmdSetup(const Args& args, Ctx ctx, const std::wstring& cmd) {
    SetupOptions opt;
    for (const auto& a : args) {
        if (a == L"--fps") opt.setFps = true;
        else if (a == L"--gpu") opt.useGpu = true;
        else if (a == L"--undo") opt.undo = true;
        else return Fail(i18n::Fmt("err.badArg", U(a)), 2);
    }
    if (opt.undo && (opt.setFps || opt.useGpu)) return Fail(i18n::Fmt("err.badArg", "--undo"), 2);
    if (cmd == L"setup-plan") {
        const auto plan = setup::Preview(opt);
        con::OutLine(plan.dump(2));
        return plan.boolVal("ok") ? 0 : 1;
    }
    if (cmd == L"__apply-setup") return setup::ApplyMachine(opt).ok() ? 0 : 1;
    const auto res = setup::Run(opt);
    if (ctx.json) {
        con::OutLine(res.ToJson().dump(2));
    } else {
        for (const auto& d : res.done) con::OutLine(i18n::Fmt("setup.stepOk", d));
        for (const auto& s : res.skipped) con::OutLine(i18n::Fmt("setup.stepSkip", s));
        for (const auto& f : res.failed) con::OutLine(i18n::Fmt("setup.stepFail", f));
        con::OutLine(res.ok() ? i18n::Tr(opt.undo ? "setup.undoDone" : "setup.done") : i18n::Tr("setup.failed"));
    }
    return res.ok() ? 0 : 1;
}

}  // namespace

void PrintHelp() {
    const bool zh = i18n::Current() == i18n::Lang::Zh;
    if (zh) {
        con::OutLine("AstraDesk " + std::string(kVersionA) + " — AI 专属独立桌面");
        con::OutLine("用法：AstraDesk [全局选项] [命令] [参数]");
        con::OutLine("");
        con::OutLine("不带命令：启动图形界面（守护进程）。再次运行会唤出已有窗口。");
        con::OutLine("");
        con::OutLine("全局选项：--channel <名称>  --state-dir <目录>  --lang zh|en  --json  --agent <名称>  --token <令牌>");
        con::OutLine("");
        con::OutLine("席位：   status [--probe] | start [--width W --height H --scale S] [--prompt] | stop [--kill] | reconnect | signin");
        con::OutLine("        show | hide | control [on|off] | quit | language zh|en");
        con::OutLine("环境：   doctor [--json] | setup-plan / setup [[--fps] [--gpu] | --undo] | rendering [status|restore]");
        con::OutLine("显示：   display [--width W --height H --scale S | --reset]");
        con::OutLine("观察：   screenshot [--out 文件] [--format png|jpeg] [--max-width N] [--region X Y W H] [--no-cursor] [--inline] [--if-frame ID [--wait-change MS]] [--no-gdi]");
        con::OutLine("        windows [--all] [--pid N] [--query 标题] | observe | wait <标题> [--pid N] | focus <标题>|--hwnd H");
        con::OutLine("窗口操作：window <focus|raise|minimize|maximize|restore|move|close> --pid N --hwnd H");
        con::OutLine("         move --x X --y Y [--width W --height H]");
        con::OutLine("前台控件：elements [--pid N] [--hwnd H] [--max-nodes 80] [--depth 5]");
        con::OutLine("         inspect [--actions] [--max-width 960] [--if-frame ID]");
        con::OutLine("         wait-element --name 名称|--id 控件ID [--kind 类型] [--enabled] [--timeout 毫秒]");
        con::OutLine("         act ACTION --pid N --hwnd H --name 名称|--id 控件ID");
        con::OutLine("         elements --actions | invoke, toggle, select, focus, expand, collapse, scroll_into_view");
        con::OutLine("         set_value --value 文本 | set_range --number N | scroll --direction up|down|left|right [--amount small|large]");
        con::OutLine("颜色：   pixels X Y [--rgb RRGGBB] ... [--tolerance N] [--wait 毫秒] [--no-gdi] [--check]");
        con::OutLine("批量输入：sequence <actions.json> [--pid N] [--hwnd H] [--check]，--check 仅校验文件");
        con::OutLine("按住和释放：mousedown [x y] | mouseup [x y] | keydown <键> | keyup <键> | release-input");
        con::OutLine("输入：   click x y | move x y | drag x1 y1 x2 y2 | scroll dy | type <文本> | key <组合键>");
        con::OutLine("进程：   run <命令> [--cwd 目录] [--timeout 毫秒] | exec start|read|list|cancel | ps [--kill PID]");
        con::OutLine("应用：   apps | launch <工具名> | codex | claude | cua | app <路径>");
        con::OutLine("启动参数：[--cwd 目录] [--check] [--arg 参数]... [-- 原样传入后续参数...]");
        con::OutLine("租约：   lease acquire|renew|release|status [--agent 名称] [--token 令牌] [--ttl 秒] [--wait 毫秒]");
        con::OutLine("指南：   guide [--read-only] [--lang zh|en] [--json]");
        con::OutLine("其它：   mcp（stdio MCP 服务器） | bench [--iterations N] [--frames N] [--payload-kib K] [--readback N] | selftest | version | help");
        con::OutLine("API:     bridge responses|chat|ollama|claude|gemini|jsonl [--list] [--only NAME,NAME] [--allow-write]");
        con::OutLine("MCP:     mcp-config codex|claude|cursor|gemini|windsurf|vscode|opencode|qwen|dsh|generic [--read-only] [--only NAME,NAME]");
    } else {
        con::OutLine("AstraDesk " + std::string(kVersionA) + " — a dedicated desktop for AI");
        con::OutLine("Usage: AstraDesk [global options] [command] [arguments]");
        con::OutLine("");
        con::OutLine("No command: start the GUI daemon. Running it again shows the existing window.");
        con::OutLine("");
        con::OutLine("Global options: --channel <name>  --state-dir <dir>  --lang zh|en  --json  --agent <name>  --token <token>");
        con::OutLine("");
        con::OutLine("Seat:    status [--probe] | start [--width W --height H --scale S] [--prompt] | stop [--kill] | reconnect | signin");
        con::OutLine("         show | hide | control [on|off] | quit | language zh|en");
        con::OutLine("Setup:   doctor [--json] | setup-plan / setup [[--fps] [--gpu] | --undo] | rendering [status|restore]");
        con::OutLine("Display: display [--width W --height H --scale S | --reset]");
        con::OutLine("Observe: screenshot [--out file] [--format png|jpeg] [--max-width N] [--region X Y W H] [--no-cursor] [--inline] [--if-frame ID [--wait-change MS]] [--no-gdi]");
        con::OutLine("         windows [--all] [--pid N] [--query title] | observe | wait <title> [--pid N] | focus <title>|--hwnd H");
        con::OutLine("Windows: window <focus|raise|minimize|maximize|restore|move|close> --pid N --hwnd H");
        con::OutLine("         move --x X --y Y [--width W --height H]");
        con::OutLine("UIA:     elements [--pid N] [--hwnd H] [--max-nodes 80] [--depth 5]");
        con::OutLine("         inspect [--actions] [--max-width 960] [--if-frame ID]");
        con::OutLine("         wait-element --name NAME|--id ID [--kind KIND] [--enabled] [--timeout MS]");
        con::OutLine("         act ACTION --pid N --hwnd H --name NAME|--id ID");
        con::OutLine("         elements --actions | invoke, toggle, select, focus, expand, collapse, scroll_into_view");
        con::OutLine("         set_value --value TEXT | set_range --number N | scroll --direction up|down|left|right [--amount small|large]");
        con::OutLine("Colors:  pixels X Y [--rgb RRGGBB] ... [--tolerance N] [--wait MS] [--no-gdi] [--check]");
        con::OutLine("Batch:   sequence <actions.json> [--pid N] [--hwnd H] [--check] (validate only)");
        con::OutLine("Hold:    mousedown [x y] | mouseup [x y] | keydown <key> | keyup <key> | release-input");
        con::OutLine("Input:   click x y | move x y | drag x1 y1 x2 y2 | scroll dy | type <text> | key <chord>");
        con::OutLine("Process: run <command> [--cwd dir] [--timeout ms] | exec start|read|list|cancel | ps [--kill PID]");
        con::OutLine("Apps:    apps | launch <tool> | codex | claude | cua | app <path>");
        con::OutLine("Launch:  [--cwd dir] [--check] [--arg value]... [-- literal arguments...]");
        con::OutLine("Lease:   lease acquire|renew|release|status [--agent name] [--token token] [--ttl s] [--wait ms]");
        con::OutLine("Guide:   guide [--read-only] [--lang zh|en] [--json]");
        con::OutLine("Other:   mcp (stdio MCP server) | bench [--iterations N] [--frames N] [--payload-kib K] [--readback N] | selftest | version | help");
        con::OutLine("API:     bridge responses|chat|ollama|claude|gemini|jsonl [--list] [--only NAME,NAME] [--allow-write]");
        con::OutLine("MCP:     mcp-config codex|claude|cursor|gemini|windsurf|vscode|opencode|qwen|dsh|generic [--read-only] [--only NAME,NAME]");
    }
}

int Run(const std::vector<std::wstring>& rawArgs) {
    // Global options first; they are also accepted after the command.
    Ctx ctx;
    ctx.token = WideToUtf8(GetEnvW(L"ASTRADESK_TOKEN"));
    Args args;
    for (size_t i = 0; i < rawArgs.size(); ++i) {
        std::wstring v;
        if (rawArgs[i] == L"--") {
            if (args.empty() || (args.front() != L"launch" && args.front() != L"app" && args.front() != L"type" &&
                                 !launcher::FindAgent(U(args.front()))))
                return Fail(i18n::Fmt("err.badArg", "--"), 2);
            args.insert(args.end(), rawArgs.begin() + i, rawArgs.end());
            break;
        }
        if (OptValue(rawArgs, i, L"--channel", v)) ctx.channel = Paths::SanitizeChannel(U(v));
        else if (OptValue(rawArgs, i, L"--agent", v)) ctx.agent = U(v);
        else if (OptValue(rawArgs, i, L"--token", v)) ctx.token = U(v);
        else if (rawArgs[i] == L"--json") ctx.json = true;
        else if (rawArgs[i] == L"--quiet") ctx.quiet = true;
        else args.push_back(rawArgs[i]);
    }
    if (args.empty()) {
        PrintHelp();
        return 0;
    }
    const std::wstring cmd = args[0];
    Args rest(args.begin() + 1, args.end());

    if (cmd == L"help" || cmd == L"--help" || cmd == L"-h") {
        PrintHelp();
        return 0;
    }
    if (cmd == L"version" || cmd == L"--version") {
        if (ctx.json) con::OutLine(Json{{"version", kVersionA}, {"name", "AstraDesk"}}.dump(-1));
        else con::OutLine("AstraDesk " + std::string(kVersionA));
        return 0;
    }
    if (cmd == L"guide") {
        if (!rest.empty() && (rest.size() != 1 || rest[0] != L"--read-only"))
            return Fail(i18n::Fmt("err.badArg", "guide"), 2);
        const auto guide = mcp::AgentGuide(!rest.empty(), i18n::Current() == i18n::Lang::Zh);
        con::OutLine(ctx.json ? guide.dump() : guide.str("text"));
        return 0;
    }
    if (cmd == L"status") return CmdStatus(rest, ctx);
    if (cmd == L"start") return CmdStart(rest, ctx);
    if (cmd == L"stop") return CmdStop(rest, ctx);
    if (cmd == L"reconnect") return CmdSimpleOp("seat.reconnect", Json::object(), ctx);
    if (cmd == L"signin") return CmdSimpleOp("seat.signin", Json::object(), ctx);
    if (cmd == L"show") return CmdSimpleOp("seat.show", Json::object(), ctx);
    if (cmd == L"hide") return CmdSimpleOp("seat.hide", Json::object(), ctx);
    if (cmd == L"quit") return CmdSimpleOp("quit", Json::object(), ctx);
    if (cmd == L"control") {
        bool viewOnly = true;
        if (!rest.empty() && rest[0] == L"on") viewOnly = false;
        else if (!rest.empty() && rest[0] == L"off") viewOnly = true;
        else if (!rest.empty() && rest[0] == L"toggle") {
            Json st = PipeClient::CallControl(ctx.channel, Json{{"op", "status"}}, 5000);
            if (!IsOk(st)) return Fail(ErrorOf(st));
            const Json* res = st.find("result");
            viewOnly = res && res->boolVal("control") ? true : false;
        }
        Json req = Request("seat.control", ctx);
        req["viewOnly"] = viewOnly;
        return CmdSimpleOp("seat.control", req, ctx);
    }
    if (cmd == L"language" || cmd == L"lang") {
        if (rest.empty()) return Fail(i18n::Fmt("err.badArg", "language"), 2);
        Json req = Request("seat.language", ctx);
        req["language"] = U(rest[0]);
        return CmdSimpleOp("seat.language", req, ctx);
    }
    if (cmd == L"doctor") {
        if (ctx.json) {
            DoctorReport rep = precond::Run(ctx.channel);
            con::OutLine(rep.ToJson().dump(2));
            return rep.ok() ? 0 : 1;
        }
        if (PipeClient::IsAlive(Paths::ControlPipe(ctx.channel), 500)) {
            Json r = PipeClient::CallControl(ctx.channel, Json{{"op", "doctor"}}, 30000);
            if (IsOk(r) && r.find("result")) {
                PrintDoctor(*r.find("result"), ctx);
                return r.find("result")->boolVal("ok", true) ? 0 : 1;
            }
        }
        DoctorReport rep = precond::Run(ctx.channel);
        PrintDoctor(rep.ToJson(), ctx);
        return rep.ok() ? 0 : 1;
    }
    if (cmd == L"setup-plan" || cmd == L"setup" || cmd == L"__apply-setup") {
        if (cmd == L"__apply-setup" && !proc::IsElevated()) return Fail(i18n::Tr("err.notElevated"), 1);
        return CmdSetup(rest, ctx, cmd);
    }
    if (cmd == L"rendering") return CmdRendering(rest, ctx);
    if (cmd == L"display") return CmdDisplay(rest, ctx);
    if (cmd == L"screenshot") return CmdScreenshot(rest, ctx);
    if (cmd == L"pixels") return CmdPixels(rest, ctx);
    if (cmd == L"sequence") return CmdSequence(rest, ctx);
    if (cmd == L"click") return CmdInput("input.click", rest, ctx);
    if (cmd == L"move") return CmdInput("input.move", rest, ctx);
    if (cmd == L"mousedown") return CmdInput("input.down", rest, ctx);
    if (cmd == L"mouseup") return CmdInput("input.up", rest, ctx);
    if (cmd == L"release-input") return CmdInput("input.release", rest, ctx);
    if (cmd == L"drag") return CmdInput("input.drag", rest, ctx);
    if (cmd == L"scroll") return CmdInput("input.scroll", rest, ctx);
    if (cmd == L"type") return CmdInput("input.text", rest, ctx);
    if (cmd == L"key") return CmdInput("input.key", rest, ctx);
    if (cmd == L"keydown") return CmdInput("input.keydown", rest, ctx);
    if (cmd == L"keyup") return CmdInput("input.keyup", rest, ctx);
    if (cmd == L"run") return CmdRun(rest, ctx);
    if (cmd == L"exec") return CmdExec(rest, ctx);
    if (cmd == L"ps") return CmdPs(rest, ctx);
    if (cmd == L"windows") return CmdDesktop("windows", rest, ctx);
    if (cmd == L"window") return CmdDesktop("window", rest, ctx);
    if (cmd == L"observe") return CmdDesktop("observe", rest, ctx);
    if (cmd == L"inspect") return CmdDesktop("inspect", rest, ctx);
    if (cmd == L"elements") return CmdDesktop("elements", rest, ctx);
    if (cmd == L"wait-element") return CmdDesktop("wait_element", rest, ctx);
    if (cmd == L"act") return CmdDesktop("act", rest, ctx);
    if (cmd == L"wait") return CmdDesktop("wait", rest, ctx);
    if (cmd == L"focus") return CmdDesktop("focus", rest, ctx);
    if (cmd == L"lease") return CmdLease(rest, ctx);
    if (cmd == L"mcp-config") return CmdMcpConfig(rest, ctx);
    if (cmd == L"apps") return CmdApps(ctx);
    if (cmd == L"launch" || cmd == L"app" || launcher::FindAgent(U(cmd))) {
        const bool app = cmd == L"app";
        const bool explicitId = cmd == L"launch" || app;
        if (explicitId && (rest.empty() || rest.front() == L"--" || rest.front().empty()))
            return Fail(i18n::Fmt("err.badArg", app ? "path" : "tool"), 2);
        const auto op = app ? "launch.app" : "launch.agent";
        // Keep transport metadata (in particular any inherited lease token)
        // out of the local argument check.
        Json launch = Json::object();
        std::string id;
        if (app) {
            launch["path"] = U(rest.front());
        } else {
            id = explicitId ? Lower(U(rest.front())) : U(cmd);
            if (id == "cua-driver") id = "cua";
            if (!launcher::FindAgent(id)) return Fail(i18n::Fmt("err.badArg", "tool"), 2);
            launch["tool"] = id;
        }
        Json argv = Json::array();
        bool check = false;
        for (size_t i = explicitId ? 1 : 0; i < rest.size(); ++i) {
            std::wstring v;
            if (rest[i] == L"--") {
                while (++i < rest.size()) argv.push(U(rest[i]));
                break;
            }
            if (OptValue(rest, i, L"--args", v)) launch["args"] = U(v);
            else if (OptValue(rest, i, L"--arg", v)) argv.push(U(v));
            else if (id == "cua" && OptValue(rest, i, L"--mode", v) && (v == L"serve" || v == L"mcp")) argv.push(U(v));
            else if (OptValue(rest, i, L"--cwd", v)) launch["cwd"] = U(v);
            else if (rest[i] == L"--check") check = true;
            else return Fail(i18n::Fmt("err.badArg", U(rest[i])), 2);
        }
        if (!argv.empty()) launch["argv"] = std::move(argv);
        if (!launcher::BuildArguments(launch)) return Fail(i18n::Fmt("err.badArg", "args"), 2);
        if (check) return PrintResult(MakeOk(std::move(launch)), ctx);
        return CmdSimpleOp(op, launch, ctx);
    }
    return Fail(i18n::Fmt("err.unknownOp", U(cmd)), 2);
}

}  // namespace astra::cli
