#include "selftest/selftest.h"
#include "selftest/bench.h"

#include "core/console.h"
#include "core/i18n.h"
#include "core/json.h"
#include "core/pipe.h"
#include "core/settings.h"
#include "update/update.h"
#include "core/setup.h"
#include "core/wts.h"
#include "daemon/lease.h"
#include "core/preconditions.h"
#include "daemon/continuity.h"
#include "daemon/shell_icons.h"
#include "daemon/ui.h"
#include <shlobj.h>
#include <wincodec.h>
#include <commctrl.h>
#include "seat/element_actions.h"
#include "rdp/pointer_guard.h"
#include "mcp/bridge.h"
#include "mcp/clients.h"
#include "mcp/catalog.h"
#include "mcp/session.h"
#include "seat/display.h"
#include "seat/capture.h"
#include "seat/pixels.h"
#include "seat/input.h"
#include "seat/desktop.h"
#include <future>
#include "seat/jobs.h"
#include "seat/launcher.h"

#include <array>
#include <cmath>

namespace astra::selftest {

namespace {

struct TestCase {
    std::string name;
    bool ok = true;
    std::vector<std::string> failures;
    uint64_t elapsedMs = 0;
};

class Suite {
public:
    explicit Suite(std::string name) : name_(std::move(name)) {}

    void Check(bool condition, const std::string& what) {
        if (condition) return;
        ok_ = false;
        if (failures_.size() < 8) failures_.push_back(what);
        totalFailures_++;
    }

    template <class A, class B>
    void Equal(const A& actual, const B& expected, const std::string& what) {
        if (actual == expected) return;
        ok_ = false;
        if (failures_.size() < 8) {
            failures_.push_back(what);
        }
        totalFailures_++;
    }

    TestCase Finish() {
        TestCase t;
        t.name = name_;
        t.ok = ok_;
        t.failures = failures_;
        return t;
    }

    bool ok() const { return ok_; }
    size_t totalFailures() const { return totalFailures_; }

private:
    std::string name_;
    bool ok_ = true;
    std::vector<std::string> failures_;
    size_t totalFailures_ = 0;
};

// ---------------------------------------------------------------- i18n

void TestI18n(TestCase& out) {
    Suite s("i18n");
    const std::vector<std::string> keys = i18n::Keys();
    s.Check(!keys.empty(), "the i18n table is empty");
    s.Check(keys.size() > 200, "expected more than 200 localized strings");

    std::vector<std::string> sorted = keys;
    std::sort(sorted.begin(), sorted.end());
    s.Check(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end(), "duplicate i18n keys");

    auto placeholders = [](std::string_view text) {
        std::vector<int> indexes;
        for (size_t i = 0; i < text.size(); ++i) {
            if (text[i] != '{') continue;
            size_t j = i + 1;
            int n = 0;
            bool digits = false;
            while (j < text.size() && text[j] >= '0' && text[j] <= '9') {
                n = n * 10 + (text[j] - '0');
                digits = true;
                ++j;
            }
            if (digits && j < text.size() && text[j] == '}') indexes.push_back(n);
            i = j;
        }
        std::sort(indexes.begin(), indexes.end());
        return indexes;
    };

    int missingZh = 0, missingEn = 0, same = 0, placeholderMismatch = 0;
    for (const std::string& key : keys) {
        const char* zh = i18n::Text(key.c_str(), i18n::Lang::Zh);
        const char* en = i18n::Text(key.c_str(), i18n::Lang::En);
        if (!zh || !*zh) missingZh++;
        if (!en || !*en) missingEn++;
        if (zh && en && std::string_view(zh) == std::string_view(en)) same++;
        if (zh && en && placeholders(zh) != placeholders(en)) placeholderMismatch++;
    }
    s.Equal(missingZh, 0, "keys missing a Chinese string");
    s.Equal(missingEn, 0, "keys missing an English string");
    // Some strings are intentionally identical (brand names, "English", "中文", ...).
    s.Check(same < 40, "too many zh/en strings are identical (untranslated?)");
    s.Equal(placeholderMismatch, 0, "zh/en placeholder mismatch");

    i18n::Set(i18n::Lang::Zh);
    s.Equal(std::string(i18n::Tr("app.name")), std::string("AstraDesk"), "zh app.name");
    s.Equal(i18n::Fmt("display.summary", 1920, 1080, 100), std::string("1920×1080 @ 100%"), "zh Fmt display.summary");
    i18n::Set(i18n::Lang::En);
    s.Equal(std::string(i18n::Tr("app.name")), std::string("AstraDesk"), "en app.name");
    s.Equal(i18n::Fmt("display.summary", 1920, 1080, 100), std::string("1920x1080 @ 100%"), "en Fmt display.summary");
    s.Equal(std::string(i18n::Tr("no.such.key")), std::string("no.such.key"), "missing key returns the key itself");
    s.Check(i18n::Parse("zh-CN") == i18n::Lang::Zh, "Parse zh-CN");
    s.Check(i18n::Parse("en-US") == i18n::Lang::En, "Parse en-US");
    s.Check(!i18n::Parse("auto").has_value(), "Parse auto is nullopt");
    s.Equal(std::string(i18n::Code(i18n::Lang::Zh)), std::string("zh"), "Code zh");
    s.Equal(std::string(i18n::Code(i18n::Lang::En)), std::string("en"), "Code en");
    out = s.Finish();
}

// ---------------------------------------------------------------- strings & encoding

void TestStrings(TestCase& out) {
    Suite s("strings");
    s.Equal(WideToUtf8(L"中文 AstraDesk"), std::string("中文 AstraDesk"), "WideToUtf8");
    s.Check(Utf8ToWide("中文 AstraDesk") == L"中文 AstraDesk", "Utf8ToWide");
    s.Check(Utf8ToWide(WideToUtf8(std::wstring(L"混合 mixed 123 😀"))) == L"混合 mixed 123 😀", "wide round trip");
    s.Equal(Trim("  hello \t\n"), std::string("hello"), "Trim");
    s.Equal(Lower("AbC-Def"), std::string("abc-def"), "Lower");
    s.Check(IEquals("Main", "main"), "IEquals");
    s.Check(!IEquals("main", "mains"), "IEquals length");

    s.Equal(Paths::SanitizeChannel("My Channel!@#/..\\x"), std::string("MyChannelx"), "SanitizeChannel");
    s.Equal(Paths::SanitizeChannel(""), std::string("main"), "SanitizeChannel empty");
    s.Check(Paths::DaemonMutex("MaIn") == Paths::DaemonMutex("main"), "case-insensitive daemon slot");
    s.Check(Paths::SeatSlotMutex("Demo") == Paths::SeatSlotMutex("demo"), "case-insensitive seat slot");
    s.Check(Paths::ControlPipe("main").find(L"astradesk-control-main") != std::wstring::npos, "ControlPipe name");
    s.Check(Paths::SeatPipe("a-b").find(L"astradesk-seat-a-b") != std::wstring::npos, "SeatPipe name");

    // Base64 round trips for all three padding cases.
    for (const std::string& input : {std::string(""), std::string("a"), std::string("ab"), std::string("abc"),
                                     std::string("hello, 中文! 1234567890"), std::string("\x00\x01\xFF\xFE", 4)}) {
        const std::string encoded = Base64Encode(input.data(), input.size());
        bool ok = false;
        const std::string decoded = Base64Decode(encoded, &ok);
        s.Check(ok && decoded == input, "Base64 round trip: " + input.substr(0, 12));
    }
    std::string raw;
    for (int i = 0; i < 4096; ++i) {
        raw.push_back(static_cast<char>(i >> 4));
        raw.push_back(static_cast<char>(((i & 15) << 4) | (i >> 8)));
        raw.push_back(static_cast<char>(i & 255));
    }
    for (int pad = 0; pad < 3; ++pad) {
        bool valid = false;
        const auto decoded = Base64Decode(Base64Encode(raw), &valid);
        s.Check(valid && decoded == raw, "all Base64 digit pairs and padding");
        raw.push_back('\xff');
    }
    s.Equal(Base64Encode("abc"), std::string("YWJj"), "Base64 abc");
    s.Equal(Base64Encode("ab"), std::string("YWI="), "Base64 ab");
    s.Equal(Base64Encode("a"), std::string("YQ=="), "Base64 a");
    bool badOk = true;
    Base64Decode("not*base64!", &badOk);
    s.Check(!badOk, "Base64Decode rejects invalid characters");

    const std::string r1 = RandomHex(16), r2 = RandomHex(16);
    s.Equal(r1.size(), size_t(32), "RandomHex length");
    s.Check(r1 != r2, "RandomHex is not constant");
    s.Equal(HexEncode("AB", 2), std::string("4142"), "HexEncode");

    // Invalid bytes become U+FFFD; valid text survives untouched.
    s.Equal(SanitizeUtf8(std::string("ok\xFF\xFEok", 6)), std::string("ok\xEF\xBF\xBD\xEF\xBF\xBDok"),
            "SanitizeUtf8 replaces invalid bytes");
    s.Equal(SanitizeUtf8("中文 ok"), std::string("中文 ok"), "SanitizeUtf8 keeps valid UTF-8");
    out = s.Finish();
}

// ---------------------------------------------------------------- JSON

void TestJson(TestCase& out) {
    Suite s("json");
    std::string err;
    std::string wide = "{";
    for (int n = 0; n < 4096; ++n) {
        if (n) wide.push_back(',');
        wide += std::format("\"item{}\":{}", n, n);
    }
    auto map = Json::parse(wide + "}");
    s.Check(map && map->size() == 4096 && map->dump() == wide + "}" &&
                !Json::parse(wide + R"(,"item\u0031":0})") && !Json::parse(wide + R"(,"item4095":0})"),
            "a large object preserves order and rejects earlier and later duplicate keys");
    Json invalidKey = Json::object();
    invalidKey.asObject().emplace_back(std::string(1, static_cast<char>(0xff)), "中文\n\t");
    auto cleanKey = Json::parse(invalidKey.dump());
    s.Check(cleanKey && cleanKey->str("�") == "中文\n\t", "repair invalid keys and preserve Unicode values");
    auto parsed = Json::parse(R"({"a":1,"b":[true,null,"x"],"c":{"n":-2.5,"big":9007199254740993},"s":"\u4e2d\u6587\ud83d\ude00"})", &err);
    s.Check(parsed.has_value(), "parse sample: " + err);
    if (parsed) {
        s.Equal(parsed->intVal("a", 0), int64_t(1), "a");
        s.Check(parsed->boolVal("b") == false, "boolVal on array is false");
        const Json* b = parsed->arrayAt("b");
        s.Check(b && b->size() == 3 && b->asArray()[0].asBool() && b->asArray()[1].isNull() &&
                    b->asArray()[2].asString() == "x",
                "array b");
        s.Equal(parsed->find("c")->doubleVal("n", 0.0), -2.5, "c.n");
        s.Equal(parsed->find("c")->intVal("big", 0), int64_t(9007199254740993LL), "int64 precision");
        s.Equal(parsed->str("s"), std::string("中文😀"), "unicode escapes");
        auto again = Json::parse(parsed->dump(), &err);
        s.Check(again.has_value() && *again == *parsed, "dump/parse round trip");
        s.Check(parsed->dump(2).find("\"a\": 1") != std::string::npos, "pretty dump");
    }

    for (const char* bad : {"", "{", "{\"a\":1,}", "[1,2", "{\"a\":1,\"a\":2}", "1 2", "01", "\"\\ud800\"", "{\"a\":}",
                            "\"\\x\"", "tru", "[1,]"}) {
        s.Check(!Json::parse(bad, &err).has_value(), std::string("rejects invalid JSON: ") + bad);
    }
    auto obj = Json::object();
    obj["k"] = "v";
    obj["n"] = 5;
    obj["arr"] = Json::array();
    obj["arr"].push(1);
    obj["arr"].push("two");
    auto rt = Json::parse(obj.dump(), &err);
    s.Check(rt.has_value() && *rt == obj, "object round trip");
    s.Check(obj.contains("k") && !obj.contains("missing"), "contains");
    obj.erase("k");
    s.Check(!obj.contains("k"), "erase");
    s.Equal(obj.dump(), std::string(R"({"n":5,"arr":[1,"two"]})"), "dump keeps insertion order and compacts");
    s.Equal(Json(true).dump(), std::string("true"), "bool dump");
    s.Equal(Json(std::string("a\"b\\c\n")).dump(), std::string("\"a\\\"b\\\\c\\n\""), "string escaping");
    s.Check(Json::parse("\"\\u0000\"").has_value(), "escaped NUL is valid");
    s.Check(Json(0x1p63).asInt(7) == 7 && Json(-0x1p63).asInt(7) == INT64_MIN &&
            Json(-1e100).asInt(7) == 7 && Json(-2.75).asInt(7) == -2,
            "integer conversion checks range before truncating");
    const auto oversized = Json::parse(R"({"n":9223372036854775808})");
    s.Check(oversized && oversized->find("n")->asInt(42) == 42, "large parsed double uses fallback");
    // Vary the position of the first escape around every SSE2 lane and
    // unaligned tail. Keep a long plain run on both sides of each marker.
    for (size_t n = 0; n < 72; ++n) {
        const std::string prefix(n, 'Z');
        const std::string tail(79 - n, '/');
        const std::string text = prefix + "\"\\\r\n\t中文🪟" + tail;
        const auto escaped = Json::parse(Json(text).dump());
        s.Check(escaped && escaped->asString() == text, "unaligned escapes and UTF-8 round trip");
        const auto plain = Json::parse("\"" + prefix + "\"");
        s.Check(plain && plain->asString() == prefix, "plain string tail");
        const std::string bad = prefix + "\xff" + tail;
        const auto fixed = Json::parse("\"" + bad + "\"");
        s.Check(!IsAscii(bad) && IsAscii(prefix) && fixed && fixed->asString() == prefix + "�" + tail,
                "UTF-8 replacement after ASCII");
        const std::string control = prefix + static_cast<char>(n % 32) + tail;
        const auto decoded = Json::parse(Json(control).dump());
        s.Check(!Json::parse("\"" + control + "\"") && decoded && decoded->asString() == control,
                "only escaped control characters are accepted");
    }
    out = s.Finish();
}

// ---------------------------------------------------------------- display math

void TestDisplay(TestCase& out) {
    Suite s("display");
    s.Equal(display::NearestScale(100), 100, "NearestScale 100");
    s.Equal(display::NearestScale(99), 100, "NearestScale 99");
    s.Equal(display::NearestScale(112), 100, "NearestScale 112");
    s.Equal(display::NearestScale(113), 125, "NearestScale 113");
    s.Equal(display::NearestScale(140), 150, "NearestScale 140");
    s.Equal(display::NearestScale(999), 500, "NearestScale 999");
    s.Equal(display::NearestScale(0), 100, "NearestScale 0");
    const auto scales = display::AllowedScales();
    s.Check(std::is_sorted(scales.begin(), scales.end()) && scales.front() == 100 && scales.back() == 500, "AllowedScales");
    s.Equal(display::MmFromPx(1920, 100), 508, "MmFromPx 1920@100");
    s.Equal(display::MmFromPx(1920, 200), 254, "MmFromPx 1920@200");
    s.Equal(display::MmFromPx(0, 100), 0, "MmFromPx 0");
    out = s.Finish();
}

// ---------------------------------------------------------------- key resolution

void TestKeys(TestCase& out) {
    Suite s("input.keys");
    auto key = input::ResolveKey("Enter");
    s.Check(key.has_value() && key->vk == VK_RETURN, "ResolveKey enter");
    key = input::ResolveKey("F5");
    s.Check(key.has_value() && key->vk == VK_F5, "ResolveKey f5");
    key = input::ResolveKey("a");
    s.Check(key.has_value() && key->vk == 'A' && !key->shift, "ResolveKey a");
    key = input::ResolveKey("pageup");
    s.Check(key.has_value() && key->vk == VK_PRIOR && key->extended, "ResolveKey pageup (extended)");
    key = input::ResolveKey("win");
    s.Check(key.has_value() && key->vk == VK_LWIN && key->extended, "ResolveKey win");
    s.Check(!input::ResolveKey("").has_value(), "ResolveKey empty");
    s.Check(!input::ResolveKey("notakey").has_value(), "ResolveKey unknown");
    s.Check(!input::ResolveKey("f25").has_value(), "ResolveKey f25");

    std::vector<input::KeyName> keys;
    s.Check(input::ResolveChord("ctrl+shift+t", keys) && keys.size() == 3, "chord ctrl+shift+t");
    if (keys.size() == 3) {
        s.Check(keys[0].vk == VK_CONTROL && keys[1].vk == VK_SHIFT && keys[2].vk == 'T', "chord keys order");
    }
    s.Check(input::ResolveChord("win+r", keys) && keys.size() == 2 && keys[0].vk == VK_LWIN && keys[1].vk == 'R', "chord win+r");
    s.Check(input::ResolveChord("ctrl++", keys) && keys.size() == 2 && keys[1].vk == VK_OEM_PLUS, "chord ctrl++");
    s.Check(input::ResolveChord("alt+tab", keys) && keys.size() == 2 && keys[1].vk == VK_TAB, "chord alt+tab");
    s.Check(!input::ResolveChord("ctrl+nope", keys), "chord unknown key");
    s.Check(!input::ResolveChord("", keys), "chord empty");
    s.Check(!input::ResolveChord("ctrl+", keys) && !input::ResolveChord("ctrl++x", keys), "malformed chords");
    s.Check(input::ResolveKey("numpadenter").value_or(input::KeyName{}).extended, "extended numpad enter");
    s.Check(input::ResolveKey("numpad5").value_or(input::KeyName{}).vk == VK_NUMPAD5, "numpad digit");

    // Exercise the actual event generator with a synchronous, in-memory sink. No desktop input.
    std::vector<INPUT> events;
    bool reject = false;
    input::WithTestSink([&](const INPUT& event) {
        events.push_back(event);
        if (reject && event.type == INPUT_KEYBOARD && event.ki.wVk == VK_OEM_PLUS) return false;
        return true;
    }, [&] {
        auto noHeld = [] {
            Json held = input::HeldState();
            return held.find("keys")->empty() && held.find("buttons")->empty();
        };
        const input::KeyName plus{VK_OEM_PLUS, false, true};
        const input::KeyName ctrl{VK_CONTROL};
        s.Check(input::KeyDown(plus) && input::IsHeld({VK_SHIFT}), "implicit Shift tracked");
        s.Check(input::Button("right", true), "right mouse down");
        input::ReleaseAll();
        s.Check(noHeld() && events.size() == 6 && events[3].mi.dwFlags == MOUSEEVENTF_RIGHTUP &&
                events.back().ki.wVk == VK_SHIFT && (events.back().ki.dwFlags & KEYEVENTF_KEYUP),
                "release button, key, implicit Shift in order");
        reject = true;
        s.Check(!input::KeyDown(plus) && noHeld(), "failed punctuation rolls back Shift");
        reject = false;
        s.Check(input::KeyDown(ctrl) && input::PressChord("ctrl+shift+t") && input::IsHeld(ctrl) &&
                !input::IsHeld({VK_SHIFT}), "chord preserves an already held modifier");
        input::ReleaseAll();
        events.clear();
        s.Check(input::Scroll(1, 2, 1) && events.size() == 2 && static_cast<LONG>(events[0].mi.mouseData) == -240 &&
                events[1].mi.mouseData == 120 && !input::Scroll(INT_MAX, 1, 20), "bounded wheel directions");
        events.clear();
        s.Check(input::TypeText(L"星🌟") && events.size() == 6 &&
                (events.back().ki.dwFlags & KEYEVENTF_KEYUP) && noHeld(), "UTF-16 surrogate and key up");
    });
    out = s.Finish();
}

void TestSequence(TestCase& out) {
    Suite s("input.sequence");
    std::vector<INPUT> events;
    size_t failEvent = SIZE_MAX;
    const auto active = [] { return true; };
    input::WithTestSink([&](const INPUT& ev) {
        events.push_back(ev);
        return events.size() != failEvent;
    }, [&] {
        Json text{{"type", "text"}, {"text", "中文🌟"}};
        const Json click{{"type", "click"}, {"x", 1}, {"y", 2}};
        Json valid{{"actions", Json::array({text, click, Json{{"type", "key"}, {"chord", "ctrl+a"}}})}};
        const auto dry = input::RunSequence(valid, {});
        s.Check(IsOk(dry) && dry.find("result")->intVal("validated") == 3 && events.empty(), "validation is dry");
        for (auto bad : {Json{{"type", "click"}, {"x", 1}},
                         Json{{"type", "move"}, {"x", -1}, {"y", 0}},
                         Json{{"type", "click"}, {"x", 2}, {"y", 0}, {"button", 1}},
                         Json{{"type", "type"}, {"text", "sample"}},
                         Json{{"type", "key"}, {"chord", "ctrl+never-a-key"}},
                         Json{{"type", "scroll"}, {"dy", "1"}},
                         Json{{"type", "pause"}, {"ms", 2001}},
                         Json{{"type", "text"}, {"text", std::string(4093, 'x')}},
                         Json{{"type", "text"}, {"text", "ok"}, {"op", "run"}}}) {
            const Json response = input::RunSequence(Json{{"actions", Json::array({text, bad})}}, active);
            s.Check(response.str("errorCode") == "bad_arg" && response.intVal("failedIndex") == 1 &&
                    response.intVal("completed", -1) == 0 && events.empty(), "invalid tail cannot send a valid prefix");
        }
        Json tooMany = Json::array();
        for (int i = 0; i < 65; ++i) tooMany.push(text);
        s.Check(!IsOk(input::RunSequence(Json{{"actions", tooMany}}, active)) && events.empty(), "limit actions");
        const Json late{{"type", "pause"}, {"ms", 1250}};
        s.Check(!IsOk(input::RunSequence(Json{{"actions", Json::array({late, late})}}, active)) && events.empty(),
                "pause budget");
        Json badTarget = valid;
        badTarget["expectedPid"] = "1";
        s.Check(!IsOk(input::RunSequence(badTarget, active)) && events.empty(), "target type checked");
        badTarget["expectedPid"] = static_cast<int64_t>(MAXDWORD);
        s.Check(input::RunSequence(badTarget, active).str("errorCode") == "target_changed" && events.empty(),
                "reject wrong foreground PID");
        const auto interrupted = input::RunSequence(valid, [&] { return events.empty(); });
        s.Check(interrupted.str("errorCode") == "seat_desktop_inactive" && interrupted.intVal("completed") == 1 &&
                interrupted.intVal("failedIndex") == 1 && events.size() == 8, "desktop change stops sequence");
        events.clear();
        const auto ok = input::RunSequence(valid, active);
        s.Check(IsOk(ok) && ok.find("result")->intVal("completed") == 3 && events.size() == 15 &&
                events[8].type == INPUT_MOUSE && events.back().ki.wVk == VK_CONTROL, "ordered input");
        events.clear();
        s.Check(input::Button("left", true) && input::RunSequence(valid, active).str("errorCode") == "input_held" &&
                events.size() == 1, "reject a batch during a manual drag");
        input::ReleaseAll();
        events.clear();
        const auto boundary = std::wstring(63, L'a') + L"🌟z";
        int chunks = 0;
        s.Check(!input::TypeText(boundary, [&] { return ++chunks == 1; }) && events.size() == 126 &&
                events.back().ki.wScan == 'a', "never split UTF-16 pair across a chunk boundary");
        events.clear();
        failEvent = 2;
        const auto failed = input::RunSequence(valid, active);
        s.Check(failed.str("errorCode") == "input_failed" && failed.intVal("completed", -1) == 0 &&
                events.size() == 3 && events.back().ki.wScan == L'中' && (events.back().ki.dwFlags & KEYEVENTF_KEYUP),
                "partial text write retries only the trailing key-up");
    });
    out = s.Finish();
}

void TestBridge(TestCase& out) {
    Suite s("ai.bridge");
    bool observer = false;
    mcp::ToolSelection available;
    s.Check(mcp::SelectTools(mcp::kDesktopTools, observer, available) && !observer &&
            available.contains("astradesk_lease") && !available.contains("astradesk_quit") &&
            !available.contains("astradesk_kill_process") && !available.contains("astradesk_stop") &&
            !available.contains("astradesk_exec_start") && !available.contains("astradesk_signin"),
            "desktop profile excludes teardown, shell and sign-in");
    for (const auto& client : mcp::kClients) {
        auto desktop = mcp::ClientConfig(client.id, "test", {}, false, false, mcp::kDesktopTools);
        auto read = mcp::ClientConfig(client.id, "test", {}, false, true);
        s.Check(desktop && desktop->find(mcp::kDesktopTools) != std::string::npos && read && read->find("--read-only") != std::string::npos &&
                read->find("--auto-daemon") == std::string::npos, std::string("MCP desktop and read-only snippets for ") + client.id);
    }
    s.Check(!mcp::ClientConfig("dsh", "test", "${credential:EXAMPLE}", false, true),
            "DSH config rejects runtime credential placeholders");
    using Format = mcp::FunctionFormat;
    const auto picture = Json{{"mime", "image/jpeg"}, {"data", "QkJC"}};
    const auto inspect = mcp::ImageResponse(MakeOk(Json{{"image", picture}, {"count", 5}}), true);
    auto unchanged = mcp::ImageResponse(MakeOk(Json{{"image", Json{{"unchanged", true}}}}), true);
    auto single = mcp::ImageResponse(MakeOk(picture), false);
    s.Check(unchanged["content"].size() == 1 && unchanged["structuredContent"]["image"].boolVal("unchanged") &&
            single["content"].size() == 2 && !single["structuredContent"].contains("data"),
            "reuse image without duplicating bytes");
    const Json fake{{"structuredContent", Json{{"width", 4}, {"token", "fixture-secret"}}},
        {"content", Json::array({Json{{"type", "text"}, {"text", "fixture-secret"}},
                                Json{{"type", "image"}, {"mimeType", "image/png"}, {"data", "YWJj"}}})}};
    for (const auto format : {Format::Jsonl, Format::Responses, Format::Chat, Format::Ollama,
                              Format::Claude, Format::Gemini}) {
        const auto combined = mcp::FunctionReply(format, "id_18", "astradesk_inspect", inspect).dump();
        s.Check(combined.find("QkJC") != std::string::npos && combined.find("QkJC") == combined.rfind("QkJC") &&
                combined.find("count") != std::string::npos, "send image once alongside controls");
        auto result = mcp::FunctionReply(format, "id_17", "astradesk_screenshot", fake);
        auto& reply = result["reply"];
        const auto serialized = result.dump();
        s.Check(result.boolVal("ok") && serialized.find("fixture-secret") == std::string::npos &&
                (format == Format::Ollama || serialized.find("id_17") != std::string::npos) &&
                serialized.find("YWJj") != std::string::npos &&
                serialized.find("YWJj") == serialized.rfind("YWJj"), "one image and no private fields");
        switch (format) {
            case Format::Responses:
                s.Check(reply["output"].size() == 2 && reply["output"].asArray()[1].str("image_url") ==
                        "data:image/png;base64,YWJj", "Responses image");
                break;
            case Format::Chat:
                s.Check(reply.str("role") == "tool" && result["images"].size() == 1 &&
                        result["images"].asArray()[0]["image_url"].str("url") == "data:image/png;base64,YWJj",
                        "Chat image");
                break;
            case Format::Ollama:
                s.Check(reply.str("role") == "tool" && reply.str("tool_name") == "astradesk_screenshot" &&
                        result["images"].size() == 1 && result["images"].asArray()[0].asString() == "YWJj" &&
                        !reply.contains("tool_call_id"), "Ollama raw image and function name");
                break;
            case Format::Claude:
                s.Check(reply.str("type") == "tool_result" && reply["content"].size() == 2 &&
                        reply["content"].asArray()[1]["source"].str("media_type") == "image/png", "Claude image");
                break;
            case Format::Gemini:
                s.Check(reply["functionResponse"]["parts"].size() == 1 &&
                        reply["functionResponse"]["parts"].asArray()[0]["inlineData"].str("data") == "YWJj",
                        "Gemini image");
                break;
            case Format::Jsonl:
                s.Check(reply["images"].size() == 1 && reply["result"].intVal("width") == 4, "JSONL image");
                break;
        }
    }
    out = s.Finish();
}

void TestElements(TestCase& out) {
    const auto name = Utf8ToWide("AstraDeskTest_" + RandomHex(16));
    HDESK fixture = CreateDesktopW(name.c_str(), nullptr, nullptr, 0,
        DESKTOP_CREATEWINDOW | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_CREATEMENU | DESKTOP_ENUMERATE,
        nullptr);
    if (!fixture) {
        out = {"desktop.elements", false, {"could not create a private test desktop"}};
        return;
    }
    ScopeExit cleanup([&] { CloseDesktop(fixture); });
    const auto command = proc::QuoteArg(Paths::ExePath()) + L" --state-dir " +
                         proc::QuoteArg(Paths::StateDir()) + L" selftest --fixture-elements";
    proc::CapturedChild child;
    std::string error;
    if (!child.Start(command, L"", false, &error, true, name)) {
        out = {"desktop.elements", false, {"private test process: " + error}};
        return;
    }
    std::string report;
    // Native control providers may spend two seconds per write on a desktop
    // that does not receive input. This deadline only applies to our isolated test.
    const auto result = child.Wait(60000, {}, [&](bool, std::string_view bytes) { report.append(bytes); });
    if (result.timedOut || result.exitCode != 0 || report != "PASS")
        out = {"desktop.elements", false, {"control test exited " + std::to_string(result.exitCode) + ": " + report}};
}

int RunElements() {
    wchar_t name[128]{};
    DWORD length = 0;
    if (!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, name, sizeof(name), &length) ||
        !std::wstring_view(name).starts_with(L"AstraDeskTest_") || wts::CurrentDesktopReceivesInput().value_or(true))
        return 2;
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(co)) return 3;
    ScopeExit uninit([&] { CoUninitialize(); });
    Suite s("desktop.elements");
    // Even a scroll pattern can implicitly focus a native control. Use a
    // non-input desktop for both the UIA caller and its window thread.
    std::promise<HWND> ready;
    auto getWindow = ready.get_future();
    std::jthread owner([&](std::stop_token stop) {
        if (wts::CurrentDesktopReceivesInput().value_or(true)) {
            ready.set_value(nullptr);
            return;
        }
        const auto hinst = GetModuleHandleW(nullptr);
        WNDCLASSW wc{};
        wc.hInstance = hinst;
        wc.lpszClassName = L"AstraDeskElementFixture";
        wc.lpfnWndProc = DefWindowProcW;
        if (!RegisterClassW(&wc)) { ready.set_value(nullptr); return; }
        ScopeExit unregister([&] { UnregisterClassW(wc.lpszClassName, hinst); });
        const auto hwnd = CreateWindowExW(WS_EX_LAYERED, wc.lpszClassName,
            L"AstraDesk UIA", WS_OVERLAPPEDWINDOW, 0, 0, 700, 390, nullptr, nullptr, hinst, nullptr);
        if (!hwnd) { ready.set_value(nullptr); return; }
        ScopeExit destroy([&] { if (IsWindow(hwnd)) DestroyWindow(hwnd); });
        const auto button = CreateWindowExW(0, L"BUTTON", L"中文 Test", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                            8, 8, 120, 30, hwnd, reinterpret_cast<HMENU>(101), hinst, nullptr);
        const auto edit = CreateWindowExW(0, L"EDIT", L"fixture-private", WS_CHILD | WS_VISIBLE | ES_PASSWORD,
                                          8, 55, 200, 30, hwnd, reinterpret_cast<HMENU>(102), hinst, nullptr);
        const auto check = CreateWindowExW(0, L"BUTTON", L"中文开关", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                           220, 55, 130, 30, hwnd, reinterpret_cast<HMENU>(103), hinst, nullptr);
        bool buttons = true;
        for (int id = 104; id <= 106; ++id) {
            buttons &= CreateWindowExW(0, L"BUTTON", id == 106 ? L"不可用" : L"重复测试",
                WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | (id == 106 ? WS_DISABLED : 0),
                8 + (id - 104) * 128, 98, 116, 30, hwnd, reinterpret_cast<HMENU>(INT_PTR(id)), hinst, nullptr) != nullptr;
        }
        const auto field = CreateWindowExW(0, L"EDIT", L"before", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                           8, 140, 230, 28, hwnd, reinterpret_cast<HMENU>(107), hinst, nullptr);
        const auto readOnly = CreateWindowExW(0, L"EDIT", L"readonly", WS_CHILD | WS_VISIBLE | ES_READONLY,
                                              8, 176, 230, 28, hwnd, reinterpret_cast<HMENU>(108), hinst, nullptr);
        INITCOMMONCONTROLSEX cc{sizeof(cc), ICC_BAR_CLASSES | ICC_TREEVIEW_CLASSES};
        InitCommonControlsEx(&cc);
        const auto slider = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE,
                                            8, 210, 230, 32, hwnd, reinterpret_cast<HMENU>(109), hinst, nullptr);
        SendMessageW(slider, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
        const auto tree = CreateWindowExW(0, WC_TREEVIEWW, L"", WS_CHILD | WS_VISIBLE | TVS_HASBUTTONS,
                                          390, 8, 260, 150, hwnd, reinterpret_cast<HMENU>(110), hinst, nullptr);
        wchar_t folder[] = L"中文项目", document[] = L"文件一";
        TVINSERTSTRUCTW row{};
        row.hParent = TVI_ROOT;
        row.hInsertAfter = TVI_LAST;
        row.item.mask = TVIF_TEXT;
        row.item.pszText = folder;
        row.hParent = TreeView_InsertItem(tree, &row);
        row.item.pszText = document;
        bool populated = row.hParent && TreeView_InsertItem(tree, &row);
        for (int i = 2; i <= 24; ++i) {
            std::wstring label = L"条目" + std::to_wstring(i);
            row.item.pszText = label.data();
            populated = populated && TreeView_InsertItem(tree, &row);
        }
        // Hidden ancestors exclude all child HWNDs from UIA's control view.
        // Only the new, non-input test desktop contains this transparent fixture.
        const bool shown = SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA) &&
            SetWindowPos(hwnd, HWND_BOTTOM, 10, 10, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_SHOWWINDOW);
        ready.set_value(button && edit && check && buttons && field && readOnly && slider && populated && shown ? hwnd : nullptr);
        while (!stop.stop_requested()) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 25, QS_ALLINPUT);
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    });
    HWND hwnd = getWindow.get();
    BYTE alpha = 255;
    s.Check(hwnd && GetLayeredWindowAttributes(hwnd, nullptr, &alpha, nullptr) && !alpha, "transparent fixture");
    if (hwnd) {
        s.Check(!IsOk(desktop::InspectElements(hwnd, 301, 2, false)), "node budget");
        // Use real UIA controls but never capture pixels on the test host.
        bool active = true;
        int reads = 0;
        const auto inspect = [&](const Json& options) {
            return desktop::InspectWindow(hwnd, options, [&] { return active; },
                [&](const Json& shot, const auto& allowed) {
                    ++reads;
                    const auto* region = shot.find("region");
                    s.Check(allowed() && region && region->intVal("width") > 0 && region->intVal("height") > 0 &&
                            region->intVal("x") >= 0 && region->intVal("y") >= 0 && shot.boolVal("inline") &&
                            !shot.contains("path") && shot.intVal("maxWidth") == 500 && !shot.boolVal("cursor") &&
                            shot.str("ifFrame") == "previous", "inline-only region and frame options");
                    if (reads == 2) active = false;
                    return MakeOk(Json{{"data", "fixture-image"}});
                }, false);
        };
        for (const auto& bad : {Json{{"path", "x"}}, Json{{"inline", false}}, Json{{"maxWidth", 3}},
                               Json{{"ifFrame", ""}}, Json{{"region", Json::object()}}})
            s.Check(inspect(bad).str("errorCode") == "bad_arg", "reject unsafe inspection options");
        s.Check(inspect(Json{{"pid", 0}}).str("errorCode") == "target_changed" && !reads, "no wrong target");
        const Json options{{"ifFrame", "previous"}, {"maxWidth", 500}, {"maxNodes", 2}};
        auto combined = inspect(options);
        s.Check(IsOk(combined) && combined["result"]["image"].str("data") == "fixture-image" &&
                combined["result"].intVal("count") == 2, "inspection with control tree");
        const auto interrupted = inspect(options);
        s.Check(interrupted.str("errorCode") == "seat_desktop_inactive" &&
                interrupted.dump().find("fixture-image") == std::string::npos && reads == 2, "drop image on desktop switch");
        const Json tree = desktop::InspectElements(hwnd, 60, 5, false, true);
        s.Check(IsOk(tree), "inspect controls: " + ErrorOf(tree));
        const auto* result = tree.find("result");
        const auto* list = result ? result->arrayAt("elements") : nullptr;
        bool button = false, redacted = false;
        if (list) {
            for (const auto& node : list->asArray()) {
                if (node.str("kind") == "button" && node.str("name") == "中文 Test") button = true;
                if (node.str("kind") == "edit" && node.boolVal("password") && !node.contains("name")) redacted = true;
                s.Check(node.intVal("parent", -2) < node.intVal("index", -1), "parent index precedes child");
            }
        }
        s.Check(button && redacted && tree.dump().find("fixture-private") == std::string::npos,
                "control names and password redaction");
        const auto target = [hwnd](Json query, bool mutate = false, bool active = true) {
            if (!query.contains("pid")) query["pid"] = GetCurrentProcessId();
            if (!query.contains("hwnd")) query["hwnd"] = reinterpret_cast<intptr_t>(hwnd);
            return desktop::TargetElement(hwnd, query, mutate, [active] { return active; }, false);
        };
        const auto found = target(Json{{"name", "中文 Test"}, {"kind", "button"}, {"enabled", true}});
        const auto* item = IsOk(found) ? found.find("result")->find("element") : nullptr;
        s.Check(item && !item->str("automationId").empty() &&
                IsOk(target(Json{{"automationId", item->str("automationId")}})), "exact control selector");
        auto missing = target(Json{{"name", "不存在"}, {"timeoutMs", 25}});
        s.Check(missing.str("errorCode") == "not_found" && missing.intVal("elapsedMs") >= 25, "control timeout");
        s.Check(target(Json{{"automationId", "102"}}).str("errorCode") == "not_found", "skip password control");
        s.Check(target(Json{{"kind", "button"}}).str("errorCode") == "bad_arg", "selector required");
        const Json toggle{{"name", "中文开关"}, {"action", "toggle"}};
        auto wrong = toggle;
        wrong["pid"] = 0;
        s.Check(target(wrong, true).str("errorCode") == "target_changed" &&
                target(toggle, true, false).str("errorCode") == "target_changed", "control target changed");
        wrong = toggle;
        wrong["hwnd"] = 0;
        s.Check(target(wrong, true).str("errorCode") == "target_changed", "control window changed");
        s.Check(target(Json{{"name", "重复测试"}, {"action", "invoke"}}, true).str("errorCode") == "ambiguous",
                "duplicate names");
        s.Check(target(Json{{"name", "不起作用"}, {"action", "invoke"}}, true).str("errorCode") == "not_found" &&
                target(Json{{"name", "不可用"}, {"action", "invoke"}}, true).str("errorCode") == "element_unavailable",
                "disabled or absent control");
        s.Check(target(Json{{"name", "AstraDesk UIA"}, {"maxNodes", 1}, {"action", "invoke"}}, true)
                    .str("errorCode") == "incomplete_tree", "incomplete scan");
        const auto shallow = desktop::InspectElements(hwnd, 60, 0, false);
        const auto* rootOnly = shallow.find("result");
        s.Check(rootOnly && rootOnly->intVal("count") == 1 && rootOnly->boolVal("depthLimitReached") &&
                !rootOnly->boolVal("truncated"), "report a read-only depth boundary without visiting children");
        const auto blocked = target(Json{{"name", "AstraDesk UIA"}, {"maxDepth", 0}, {"action", "invoke"}}, true);
        s.Check(blocked.str("errorCode") == "incomplete_tree" && blocked.boolVal("depthLimitReached") &&
                blocked.boolVal("truncated"), "refuse a single match with unexamined descendants");
        const auto toggled = target(toggle, true);
        const auto checked = [&] { return SendDlgItemMessageW(hwnd, 103, BM_GETCHECK, 0, 0) == BST_CHECKED; };
        for (int i = 0; i < 50 && !checked(); ++i) Sleep(10);
        s.Check(IsOk(toggled) && toggled.find("result")->boolVal("dispatched") && checked(),
                "toggle real fixture checkbox: " + ErrorOf(toggled));
        const Json write{{"automationId", "107"}, {"action", "set_value"}, {"value", "中文表单🌏"}};
        const auto written = target(write, true);
        s.Check(IsOk(written) && written.find("result")->boolVal("verified") &&
                written.dump().find("中文表单") == std::string::npos, "verified private write: " + ErrorOf(written));
        auto altered = write;
        altered["value"] = "";
        const auto cleared = target(altered, true);
        s.Check(IsOk(cleared) && cleared.find("result")->boolVal("verified"), "clear field: " + ErrorOf(cleared));
        altered["automationId"] = "108";
        s.Check(!IsOk(target(altered, true)), "no write on read-only field");
        altered["automationId"] = "102";
        s.Check(target(altered, true).str("errorCode") == "not_found", "no write on password");
        altered = write;
        altered["value"] = std::string(4097, 'x');
        s.Check(target(altered, true).str("errorCode") == "bad_arg", "oversized field value");
        s.Check(!desktop::uia::ValidAction(Json{{"action", "set_value"}}, true) &&
                !desktop::uia::ValidAction(Json{{"action", "invoke"}, {"value", ""}}, true) &&
                !desktop::uia::ValidAction(Json{{"action", "scroll"}, {"direction", "in"}}, true) &&
                desktop::uia::ValidAction(Json{{"action", "scroll"}, {"direction", "up"}, {"amount", "large"}}, true),
                "control-specific parameters");
        Json range{{"automationId", "109"}, {"action", "set_range"}, {"number", 37}};
        const auto changed = target(range, true);
        s.Check(IsOk(changed) && changed.find("result")->boolVal("verified") &&
                SendDlgItemMessageW(hwnd, 109, TBM_GETPOS, 0, 0) == 37, "change slider: " + ErrorOf(changed));
        range["number"] = 101;
        s.Check(!IsOk(target(range, true)) && SendDlgItemMessageW(hwnd, 109, TBM_GETPOS, 0, 0) == 37, "slider limit");
        s.Check(tree.dump().find("\"range\"") != std::string::npos && tree.dump().find("\"toggleState\"") != std::string::npos,
                "report slider range and checkbox state");
        const auto expanded = target(Json{{"name", "中文项目"}, {"action", "expand"}}, true);
        s.Check(IsOk(expanded) && IsOk(target(Json{{"name", "文件一"}, {"timeoutMs", 500}})),
                "expand tree: " + ErrorOf(expanded));
        const HWND view = GetDlgItem(hwnd, 110);
        const auto before = TreeView_GetFirstVisible(view);
        const auto scroll = target(Json{{"automationId", "110"}, {"action", "scroll"}, {"direction", "down"}}, true);
        for (int i = 0; i < 50 && TreeView_GetFirstVisible(view) == before; ++i) Sleep(10);
        s.Check(IsOk(scroll) && TreeView_GetFirstVisible(view) != before, "scroll tree: " + ErrorOf(scroll));
        // ScrollIntoView on the native tree asks for foreground permission.
        // Exercise that pattern in the live seat fixture, never on an inactive desktop.
        const auto back = target(Json{{"automationId", "110"}, {"action", "scroll"}, {"direction", "up"}}, true);
        for (int i = 0; i < 50 && TreeView_GetFirstVisible(view) != before; ++i) Sleep(10);
        s.Check(IsOk(back) && TreeView_GetFirstVisible(view) == before, "scroll back: " + ErrorOf(back));
        const auto collapsed = target(Json{{"name", "中文项目"}, {"action", "collapse"}}, true);
        s.Check(IsOk(collapsed), "collapse tree: " + ErrorOf(collapsed));
        const auto limited = desktop::InspectElements(hwnd, 1, 3, false);
        s.Check(IsOk(limited) && limited.find("result")->boolVal("truncated") &&
                limited.find("result")->intVal("count") == 1, "node limit");
        const auto root = desktop::InspectElements(hwnd, 50, 0, false);
        s.Check(IsOk(root) && root.find("result")->intVal("count") == 1, "depth limit");

        // Only the fully transparent test window may move or close.
        const auto run = [](const Json& req, bool enabled = true, bool legacy = false) {
            return desktop::WindowAction(req, [enabled] { return enabled; }, legacy);
        };
        const Json id{{"pid", GetCurrentProcessId()}, {"hwnd", reinterpret_cast<intptr_t>(hwnd)}};
        auto bad = id;
        bad["action"] = "close";
        bad["pid"] = GetCurrentProcessId() + 1;
        s.Check(run(bad).str("errorCode") == "target_changed", "reject stale window owner");
        bad.erase("action");
        s.Check(run(bad, true, true).str("errorCode") == "target_changed", "legacy focus also checks owner");
        bad = id;
        bad["title"] = "wrong title";
        s.Check(run(bad, true, true).str("errorCode") == "target_changed", "combined window selectors");
        bad = id;
        bad["action"] = "close";
        bad["hwnd"] = reinterpret_cast<intptr_t>(view);
        s.Check(run(bad).str("errorCode") == "target_changed", "reject a child HWND");
        s.Check(!desktop::ValidWindowAction(Json::object(), true) &&
                !desktop::ValidWindowAction(Json{{"pid", GetCurrentProcessId()}, {"action", "close"}}),
                "require a target for window actions");
        Json move = id;
        move["action"] = "move";
        move["x"] = 1;
        move["y"] = 2;
        move["width"] = 723;
        s.Check(run(move).str("errorCode") == "bad_arg", "paired window dimensions");
        move["height"] = 421;
        s.Check(run(move, false).str("errorCode") == "target_changed", "inactive desktop refuses window actions");
        const bool alreadyForeground = GetForegroundWindow() == hwnd;
        const auto moved = run(move);
        RECT actual{};
        s.Check(IsOk(moved) && moved.find("result")->boolVal("verified"), "move result: " + moved.dump());
        const bool measured = GetWindowRect(hwnd, &actual) != FALSE;
        s.Check(measured && actual.left == 1 && actual.top == 2 && actual.right == 724 && actual.bottom == 423,
                std::format("unexpected bounds {},{},{},{}", actual.left, actual.top, actual.right, actual.bottom));
        s.Check(alreadyForeground || GetForegroundWindow() != hwnd, "move activated a background window");
        const auto filtered = desktop::ListWindows(true, GetCurrentProcessId(), "ASTRADESK uia");
        s.Check(filtered.size() == 1 && filtered.front().hwnd == hwnd &&
                desktop::ListWindows(true, GetCurrentProcessId(), "mismatch").empty(), "window filters");
        for (const auto* verb : {"raise", "maximize", "restore", "minimize", "restore"}) {
            auto change = id;
            change["action"] = verb;
            const auto response = run(change);
            s.Check(IsOk(response) && response.find("result")->boolVal("verified"),
                    std::string("window ") + verb + " " + response.dump());
        }
        auto close = id;
        close["action"] = "close";
        const auto closed = run(close);
        s.Check(IsOk(closed) && closed.find("result")->boolVal("closed") && !IsWindow(hwnd),
                "normal close request: " + ErrorOf(closed));
    }
    std::string report;
    for (const auto& failure : s.Finish().failures) report += failure + "\n";
    if (s.ok()) report = "PASS";
    DWORD count = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), report.data(), static_cast<DWORD>(report.size()), &count, nullptr);
    return s.ok() ? 0 : 1;
}

// ---------------------------------------------------------------- pointer guard policy

void TestGuard(TestCase& out) {
    Suite s("guard.policy");
    for (bool input : {false, true}) {
        for (bool visible : {false, true}) {
            for (bool foreground : {false, true}) {
                const bool expected = input && visible && foreground;
                s.Check(guard::Allows(input, visible, foreground) == expected, "Allows truth table");
            }
        }
    }
    const Json st = guard::Status();
    s.Check(st.isObject() && st.contains("installed") && st.contains("suppressed") && st.contains("forwarded"),
            "Status shape");
    out = s.Finish();
}

void TestSetupSafety(TestCase& out) {
    Suite s("setup.safety");
    using wts::ChildState;
    using wts::ClassifyChild;
    using setup::Change;
    using setup::DecideChange;
    s.Check(ClassifyChild(true, MAXDWORD, 2).state == ChildState::Empty &&
            !ClassifyChild(true, MAXDWORD, 2).id, "WTS_CURRENT_SESSION is never a child");
    const auto absent = ClassifyChild(false, MAXDWORD, 2, ERROR_NOT_FOUND);
    s.Check(absent.state == ChildState::Empty && !absent.id, "Windows 11 reports no child with error 1168 and -1");
    const auto unknown = ClassifyChild(false, 0, 2);
    s.Check(wts::ConfirmAbsence(absent, 29, true, false, ERROR_SUCCESS) &&
            wts::ConfirmAbsence(unknown, 29, true, false, ERROR_CTX_WINSTATION_NOT_FOUND) &&
            wts::ConfirmAbsence(unknown, 29, true, false, ERROR_NOT_FOUND) &&
            !wts::ConfirmAbsence(unknown, 29, true, false, ERROR_ACCESS_DENIED) &&
            !wts::ConfirmAbsence(unknown, 29, true, false, ERROR_SUCCESS) &&
            !wts::ConfirmAbsence(absent, 29, false, false, ERROR_NOT_FOUND) &&
            !wts::ConfirmAbsence(absent, 29, true, true, ERROR_NOT_FOUND) &&
            !wts::ConfirmAbsence(ClassifyChild(true, 29, 2), 29, true, false, ERROR_NOT_FOUND),
            "a missing child requires corroboration before completing logoff");
    s.Check(ClassifyChild(false, MAXDWORD, 2).state == ChildState::Unknown &&
            ClassifyChild(false, MAXDWORD, 2, ERROR_ACCESS_DENIED).state == ChildState::Unknown &&
            ClassifyChild(false, MAXDWORD, 2, RPC_S_SERVER_UNAVAILABLE).state == ChildState::Unknown &&
            ClassifyChild(false, MAXDWORD, 0, ERROR_NOT_FOUND).state == ChildState::Unknown &&
            ClassifyChild(false, 0, 2, ERROR_NOT_FOUND).state == ChildState::Unknown &&
            ClassifyChild(false, 15, 2, ERROR_NOT_FOUND).state == ChildState::Unknown &&
            ClassifyChild(false, 15, 2).state == ChildState::Unknown, "ambiguous failures never mean vacant");
    s.Check(ClassifyChild(true, 0, 2).state == ChildState::Unknown &&
            ClassifyChild(true, 2, 2).state == ChildState::Unknown &&
            ClassifyChild(true, 12, 0).state == ChildState::Unknown, "reject session 0 and parent");
    s.Check(ClassifyChild(true, 15, 2).state == ChildState::Present &&
            ClassifyChild(true, 15, 2).id == 15, "classify occupied child");
    s.Check(DecideChange(false, 1, 1, false) == Change::Leave &&
            DecideChange(true, 1, 1, false) == Change::Leave, "leave external settings alone");
    s.Check(DecideChange(false, std::nullopt, 15, false) == Change::Set &&
            DecideChange(false, 0, 1, false) == Change::Set, "explicitly configure missing and disabled options");
    s.Check(DecideChange(true, 15, 15, true) == Change::Restore, "restore owned value");
    s.Check(DecideChange(true, 18, 15, true) == Change::Preserve &&
            DecideChange(true, std::nullopt, 1, true) == Change::Preserve, "preserve external changes");
    const auto preview = setup::Preview({false, false, true});
    s.Check(preview.boolVal("dryRun") && !preview.boolVal("willLogoff", true) &&
            !preview.boolVal("willRestartService", true) &&
            (!preview.boolVal("canApply") || preview.str("childSessionState") == "empty"), "read-only setup plan");
    out = s.Finish();
}

// ---------------------------------------------------------------- settings

void TestUpdates(TestCase& out) {
    Suite s("updates");
    // Signed, non-installable version and the SHA-256 of the three ASCII bytes abc.
    const std::string fixture = R"DELIM({"version":"0.0.0","size":3,"sha256":"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad","signature":"RAlWUgLFetU1uoqwCSNFxxyrYub0bnncztrW2F1K9XgNvgGDYMcVxhMxZKJzm84vfHUlx8C/ZWbYq3wT6hhbZA=="})DELIM";
    update::Release release;
    s.Check(update::VerifyManifest(fixture, release), "signed release");
    s.Check(update::VerifyPackage(release, {'a', 'b', 'c'}), "valid installer digest");
    s.Check(!update::VerifyPackage(release, {'a', 'b', 'x'}) && !update::VerifyPackage(release, {'a', 'b'}),
            "tampered and truncated packages");
    auto modified = fixture;
    modified.replace(modified.find("0.0.0"), 5, "9.9.9");
    s.Check(!update::VerifyManifest(modified, release), "forged upgrade");
    auto json = Json::parse(fixture).value();
    json["size"] = 67108865;
    s.Check(!update::VerifyManifest(json.dump(), release), "excessive length");
    json["size"] = 3;
    json["signature"] = "bad";
    s.Check(!update::VerifyManifest(json.dump(), release), "invalid signature");
    for (const auto version : {"", "0.5", "1.0.1-rc1", "1.0.0.0", "2.00.0", "256.1.0", "1.0.65536", "2/../"})
        s.Check(!update::Newer(version, "0.5.0"), "reject unsafe version");
    s.Check(update::Newer("0.10.0", "0.9.99") && !update::Newer("0.5.0", "0.5.0") &&
            !update::Newer("0.4.3", "0.5.0"), "numeric versions, no downgrade");
    out = s.Finish();
}

void TestSettings(TestCase& out) {
    Suite s("settings");
    Settings a;
    a.language = "zh";
    a.theme = "dark";
    a.channel = "work";
    a.width = 2560;
    a.height = 1440;
    a.scale = 150;
    a.signIn = true;
    a.viewer.compactSidebar = true;
    a.viewer.windowsKeys = false;
    a.viewer.clipboard = true;
    a.viewer.audio = true;
    a.viewer.graphicsCompatibility = true;
    a.viewer.showWindow = false;
    a.viewer.animations = false;
    a.viewer.autoUpdate = false;
    a.viewer.notifyOnHide = false;
    const Json j = a.ToJson();
    const Settings b = Settings::FromJson(j);
    s.Equal(b.language, std::string("zh"), "language");
    s.Equal(b.theme, std::string("dark"), "theme");
    s.Equal(Settings::FromJson(Json{{"theme", "invalid"}}).theme, std::string("system"), "system theme fallback");
    s.Equal(b.channel, std::string("work"), "channel");
    s.Equal(b.width, 2560, "width");
    s.Equal(b.height, 1440, "height");
    s.Equal(b.scale, 150, "scale");
    s.Equal(b.signIn, true, "signIn");
    s.Equal(b.viewer.windowsKeys, false, "windowsKeys");
    s.Equal(b.viewer.clipboard, true, "clipboard");
    s.Equal(b.viewer.audio, true, "audio");
    s.Equal(b.viewer.graphicsCompatibility, true, "compatible graphics");
    s.Equal(b.viewer.showWindow, false, "showWindow");
    s.Check(a.viewer == b.viewer, "viewer preferences survive a config round trip");
    const Settings defaults = Settings::FromJson(Json::object());
    s.Check(defaults.viewer == ViewerPreferences{} && defaults.viewer.autoUpdate && defaults.viewer.animations && defaults.viewer.notifyOnHide &&
            !defaults.viewer.compactSidebar && !defaults.viewer.clipboard && !defaults.viewer.audio &&
            !defaults.viewer.graphicsCompatibility,
            "old configs keep the expanded sidebar and private redirection defaults");
    s.Equal(defaults.width, 1920, "default width");
    s.Equal(defaults.channel, std::string("main"), "default channel");
    s.Equal(defaults.language, std::string("auto"), "default language");
    const Settings junk = Settings::FromJson(Json::parse("{\"width\":\"x\",\"height\":-5}").value_or(Json::object()));
    s.Equal(junk.width, 1920, "invalid width falls back to the default");
    s.Equal(junk.height, 1080, "negative height falls back to the default");
    out = s.Finish();
}

// ---------------------------------------------------------------- envelopes

void TestEnvelope(TestCase& out) {
    Suite s("pipe.envelope");
    for (const auto op : {"run", "desktop.wait", "exec.read"}) {
        auto value = TimeoutsFor(Json{{"op", op}, {"timeoutMs", INT64_MAX}, {"waitMs", INT64_MAX}});
        s.Check(value.workMs >= 60000 && value.workMs <= 600000 && value.seatMs > value.workMs &&
                value.clientMs > value.seatMs && value.clientMs < 630000, std::string("nested deadlines for ") + op);
    }
    s.Check(TimeoutsFor(Json{{"op", "exec.read"}, {"waitMs", 55000}}).workMs == 55000 &&
            TimeoutsFor(Json{{"op", "desktop.wait"}, {"timeoutMs", 0}}).workMs == 0 &&
            TimeoutsFor(Json{{"op", "run"}}).workMs == 60000 &&
            TimeoutsFor(Json{{"op", "seat.start"}}).clientMs >= 135000 &&
            TimeoutsFor(Json{{"op", "seat.stop"}}).workMs >= 65000 &&
            TimeoutsFor(Json{{"op", "seat.stop"}, {"timeoutMs", 2500}}).workMs == 2500 &&
            TimeoutsFor(Json{{"op", "seat.kill"}, {"timeoutMs", -15}}).clientMs >= 16000, "operation defaults");
    const Json ok = MakeOk(Json{{"x", 1}});
    s.Check(IsOk(ok), "MakeOk is ok");
    s.Equal(ok.find("result")->intVal("x", 0), int64_t(1), "MakeOk result");
    const Json err = MakeError("boom", "bad_thing", Json{{"holder", "a"}, {"ok", true}, {"error", "nope"}});
    s.Check(!IsOk(err), "MakeError is not ok");
    s.Equal(ErrorOf(err), std::string("boom"), "ErrorOf message");
    s.Equal(err.str("errorCode"), std::string("bad_thing"), "ErrorOf code");
    s.Equal(err.str("holder"), std::string("a"), "error extra survives");
    s.Equal(err.str("error"), std::string("boom"), "extra cannot overwrite error");
    s.Equal(ErrorOf(Json()), std::string("request failed"), "ErrorOf fallback");
    s.Check(!IsOk(Json()), "empty response is not ok");
    out = s.Finish();
}

// ---------------------------------------------------------------- lease

void TestLease(TestCase& out) {
    Suite s("lease");
    lease::LeaseManager mgr;
    const Json a = mgr.Acquire("selftest-a", "", 1, 0, 0);
    s.Check(IsOk(a), "acquire");
    const Json* ar = a.find("result");
    s.Check(ar && ar->boolVal("granted") && ar->boolVal("renewed", true) == false, "granted, not renewed");
    const std::string token = ar ? ar->str("token") : std::string();
    s.Check(token.size() == 32, "token is 32 hex chars");
    s.Equal(ar ? ar->intVal("ttlSeconds", 0) : 0, int64_t(lease::LeaseManager::kMinTtl), "ttl clamped to minimum");

    s.Check(mgr.BlockedBy("selftest-b", "").has_value(), "other agent is blocked");
    s.Check(mgr.BlockedBy("selftest-a", "").has_value(), "name alone does not confer ownership");
    const auto sameName = mgr.Acquire("selftest-a", "", 30, 0, 0);
    s.Check(sameName.find("result") && !sameName.find("result")->boolVal("granted") &&
                !sameName.find("result")->contains("token"), "empty token cannot recover another lease");
    s.Check(!IsOk(mgr.Renew("selftest-a", "", 10)) && !IsOk(mgr.Release("selftest-a", "")),
            "empty token cannot renew or release");
    s.Check(!mgr.BlockedBy("selftest-a", token).has_value(), "holder is not blocked");
    s.Check(mgr.BlockedBy("selftest-a", "wrong").has_value(), "holder with wrong token is blocked");

    const Json b = mgr.Acquire("selftest-b", "", 60, 0, 0);
    s.Check(IsOk(b) && b.find("result") && b.find("result")->boolVal("granted") == false, "second agent not granted");
    s.Equal(b.find("result") ? b.find("result")->str("holder") : std::string(), std::string("selftest-a"), "holder reported");

    const Json again = mgr.Acquire("selftest-a", token, 60, 0, 0);
    s.Check(IsOk(again) && again.find("result")->boolVal("renewed") && again.find("result")->str("token") == token,
            "same agent re-acquires with the same token");

    const Json mismatch = mgr.Renew("selftest-b", "", 60);
    s.Check(!IsOk(mismatch) && mismatch.str("errorCode") == "lease_mismatch", "renew by other agent is rejected");
    const Json renewed = mgr.Renew("selftest-a", token, 30);
    s.Check(IsOk(renewed) && renewed.find("result")->intVal("ttlSeconds", 0) == 30, "renew");

    const Json badRelease = mgr.Release("selftest-a", "wrong");
    s.Check(!IsOk(badRelease) && badRelease.str("errorCode") == "lease_mismatch", "release with wrong token rejected");
    const Json released = mgr.Release("selftest-a", token);
    s.Check(IsOk(released) && released.find("result")->boolVal("released"), "release");
    s.Check(!mgr.Status().boolVal("held", true), "status free after release");
    s.Check(mgr.BlockedBy("selftest-a", token).has_value() && !mgr.BlockedBy("selftest-a", "").has_value(),
            "released token cannot authorize a write");
    s.Check(mgr.Acquire("missing-owner", "", 20, 0, MAXDWORD).str("errorCode") == "client_unavailable" &&
            !mgr.Status().boolVal("held"), "invalid owner process rejected");
    const Json nothing = mgr.Release("selftest-a", token);
    s.Check(IsOk(nothing) && nothing.find("result")->boolVal("released", true) == false, "releasing nothing is a no-op");

    s.Check(IsOk(mgr.Acquire("selftest-a", "", 60, 0, 0)), "re-acquire");
    mgr.ForceRelease("test");
    s.Check(!mgr.Status().boolVal("held", true), "force release");

    std::atomic<bool> mayRestore{false};
    mgr.Start([&](const lease::LeaseInfo&, const std::string&) {
        const auto end = NowMs() + 2000;
        while (!mayRestore && NowMs() < end) Sleep(1);
    });
    const Json first = mgr.Acquire("one", "", 30, 0, 0);
    const auto* granted = first.find("result");
    if (granted) {
        mgr.Release("one", granted->str("token"));
        const Json busy = mgr.Acquire("two", "", 30, 0, 0);
        s.Check(busy.find("result") && !busy.find("result")->boolVal("granted") &&
                    busy.find("result")->boolVal("restoring"), "restoration precedes next grant");
        mayRestore = true;
        const auto next = mgr.Acquire("two", "", 30, 3000, 0);
        s.Check(next.find("result") && next.find("result")->boolVal("granted"), "wait for restoration");
    } else {
        s.Check(false, "could not acquire first lease");
    }
    mgr.Stop();
    mgr.Start({});
    s.Check(!mgr.Status().boolVal("held"), "watchdog restart cleared the grant");
    const auto live = mgr.Acquire("owner", "", 20, 0, GetCurrentProcessId());
    s.Check(IsOk(live) && live.find("result")->boolVal("granted") && mgr.Current().clientPid == GetCurrentProcessId(),
            "non-exited owner");
    mgr.Stop();
    out = s.Finish();
}

// Child fixtures exercise the same CreateProcess / pipe path as a real command,
// without relying on a shell code page or an external test program.
// A disposable editor for tools/live-smoke.ps1. It never generates input and never
// writes window contents to stdout. Only the test's exact marker produces an acknowledgement.
int RunSeatFixture() {
    const HINSTANCE hinst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = L"AstraDeskSeatFixture";
    wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            const RECT marker{16, 12, 48, 36};
            const bool done = GetWindowLongPtrW(hwnd, GWLP_USERDATA) != 0;
            SetDCBrushColor(dc, done ? RGB(32, 214, 84) : RGB(225, 54, 42));
            FillRect(dc, &marker, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            EndPaint(hwnd, &ps);
            return 0;
        }
        if (msg == WM_SETFOCUS) {
            if (HWND edit = GetDlgItem(hwnd, 8)) SetFocus(edit);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    };
    if (!RegisterClassW(&wc)) return 2;
    HWND win = CreateWindowExW(0, wc.lpszClassName, L"AstraDesk input check", WS_OVERLAPPEDWINDOW,
                                60, 60, 480, 210, nullptr, nullptr, hinst, nullptr);
    if (!win) return 3;
    ScopeExit close([&] { if (IsWindow(win)) DestroyWindow(win); });
    CreateWindowExW(0, L"STATIC", L"AstraDesk input check", WS_VISIBLE | WS_CHILD, 56, 12, 370, 24,
                    win, nullptr, hinst, nullptr);
    HWND edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_VISIBLE | WS_CHILD | ES_AUTOHSCROLL,
                                16, 44, 416, 36, win, reinterpret_cast<HMENU>(8), hinst, nullptr);
    if (!edit) return 4;
    INITCOMMONCONTROLSEX cc{sizeof(cc), ICC_TREEVIEW_CLASSES};
    if (!InitCommonControlsEx(&cc)) return 8;
    HWND tree = CreateWindowExW(0, WC_TREEVIEWW, L"", WS_CHILD | WS_VISIBLE,
                                16, 84, 416, 68, win, reinterpret_cast<HMENU>(9), hinst, nullptr);
    if (!tree) return 9;
    TVINSERTSTRUCTW row{};
    row.hParent = TVI_ROOT;
    row.hInsertAfter = TVI_LAST;
    row.item.mask = TVIF_TEXT;
    for (int i = 1; i <= 24; ++i) {
        auto label = L"AstraDesk Row " + std::to_wstring(i);
        row.item.pszText = label.data();
        if (!TreeView_InsertItem(tree, &row)) return 10;
    }
    ShowWindow(win, SW_SHOW);
    // A captured job starts with STARTF_USESHOWWINDOW + SW_HIDE.
    ShowWindow(win, SW_SHOWNORMAL);
    SetFocus(edit);
    POINT sample{32, 24};
    if (!ClientToScreen(win, &sample)) return 6;
    const auto ready = std::format("READY {} {}\n", sample.x, sample.y);
    DWORD written = 0;
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), ready.data(), static_cast<DWORD>(ready.size()), &written, nullptr))
        return 7;
    const auto end = NowMs() + 300000;
    bool acknowledged = false;
    while (IsWindow(win) && NowMs() < end) {
        MSG m{};
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (!acknowledged) {
            wchar_t value[64]{};
            GetWindowTextW(edit, value, static_cast<int>(std::size(value)));
            if (std::wstring_view(value) == L"中文-OK") {
                DWORD n = 0;
                SetWindowLongPtrW(win, GWLP_USERDATA, 1);
                InvalidateRect(win, nullptr, FALSE);
                UpdateWindow(win);
                WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), "INPUT_OK", 8, &n, nullptr);
                acknowledged = true;
            }
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
    }
    return acknowledged ? 0 : 5;
}

int RunFixture(const std::wstring& kind) {
    if (kind == L"--fixture-seat") return RunSeatFixture();
    if (kind == L"--fixture-elements") return RunElements();
    if (kind == L"--fixture-sleep") {
        Sleep(15000);
        return 0;
    }
    auto write = [](DWORD stream, const std::string& data) {
        DWORD written = 0;
        return WriteFile(GetStdHandle(stream), data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
               written == data.size();
    };
    if (kind == L"--fixture-watch") {
        for (int i = 0; i < 43200; ++i) {
            if (!write(STD_OUTPUT_HANDLE, std::to_string(i) + "\n")) return 1;
            Sleep(1000);
        }
        return 0;
    }
    if (kind == L"--fixture-streams") {
        if (!write(STD_OUTPUT_HANDLE, "中文") || !write(STD_ERROR_HANDLE, "诊断")) return 1;
        return 37;
    }
    if (kind == L"--fixture-large") {
        const std::string block(4096, 'a');
        for (int i = 0; i < 520; ++i) {
            if (!write(STD_OUTPUT_HANDLE, block) || !write(STD_ERROR_HANDLE, block)) return 1;
        }
        return 0;
    }
    return 2;
}

void TestLauncher(TestCase& out) {
    Suite s("launch.windows");
    Json literals = Json::array();
    for (const auto* word : {"", "--json", "a b\\", "中文", "a\"b"}) literals.push(word);
    const auto line = launcher::BuildArguments(Json{{"argv", literals}});
    s.Check(line && *line == L"\"\" --json \"a b\\\\\" 中文 \"a\\\"b\"", "literal argument boundaries");
    s.Check(!launcher::BuildArguments(Json{{"args", ""}, {"argv", literals}}) &&
            !launcher::BuildArguments(Json{{"args", std::string("a\0b", 3)}}) &&
            !launcher::BuildArguments(Json{{"argv", "not an array"}}), "invalid argument types or combinations");
    const auto dir = std::filesystem::path(Paths::StateDir()) / Utf8ToWide("launch & qa " + RandomHex(6));
    const auto name = Utf8ToWide("qa" + RandomHex(6));
    const auto base = (dir / name).wstring();
    if (!EnsureDir(dir.native())) {
        s.Check(false, "create launch fixture");
        out = s.Finish();
        return;
    }
    ScopeExit cleanup([&] {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    });
    s.Check(WriteFileText(base, "#!/bin/sh\n"), "extensionless npm stub");
    s.Check(proc::ResolveExecutable(name, {dir.native()}).empty(), "ignore POSIX shim");
    const auto batch = base + L".cmd";
    s.Check(WriteFileText(batch, "@echo off\r\necho [%1][%2]\r\n"), "batch fixture");
    s.Check(proc::ResolveExecutable(name, {dir.native()}) == batch, "resolve batch file");
    std::string error;
    auto cmd = launcher::PrepareCommand(batch, L"\"two words\" \"a&b\"", &error);
    auto run = proc::RunCapture(proc::QuoteArg(cmd.executable) + L" " + cmd.arguments, dir.native(), 5000);
    s.Check(run.started && run.exitCode == 0 && Trim(run.output) == "[\"two words\"][\"a&b\"]",
            "spaced path, batch quoting, literal ampersand");
    s.Check(launcher::PrepareCommand(batch, L"%PATH%", &error).executable.empty(), "reject shell expansion");
    s.Check(WriteFileText(base + L".exe", ""), "native fixture");
    s.Check(proc::ResolveExecutable(name, {dir.native()}) == base + L".exe", "native executable wins");
    const auto js = dir / L"node_modules\\@openai\\codex\\bin\\codex.js";
    const auto node = (dir / L"node.exe").wstring();
    s.Check(EnsureDir(js.parent_path().native()) && WriteFileText(js.native(), "") &&
            WriteFileText(node, ""), "npm fixture");
    cmd = launcher::PrepareCommand((dir / L"codex.cmd").native(), L"--version", &error);
    s.Check(cmd.executable == node && cmd.arguments == proc::QuoteArg(js.native()) + L" --version" &&
            !cmd.useTerminal, "launch Node CLI directly");
    const auto claude = dir / L"node_modules\\@anthropic-ai\\claude-code\\cli.js";
    s.Check(EnsureDir(claude.parent_path().native()) && WriteFileText(claude.native(), ""), "Claude npm fixture");
    cmd = launcher::PrepareCommand((dir / L"claude.cmd").native(), L"--version", &error);
    s.Check(cmd.executable == node && cmd.arguments == proc::QuoteArg(claude.native()) + L" --version" &&
            !cmd.useTerminal, "Claude Node CLI");
    const auto apps = launcher::Status(false);
    s.Check(apps.arrayAt("agents") && apps.arrayAt("agents")->size() == std::size(launcher::kAgents), "catalog size");
    for (const auto& spec : launcher::kAgents)
        s.Check(launcher::FindAgent(spec.id) == &spec, "unique agent id");
    if (const auto* catalog = apps.arrayAt("agents")) {
        for (const auto& app : catalog->asArray())
            s.Check(!app.boolVal("running") && !app.contains("pid"), "ignore host processes");
    }
    s.Check(!launcher::FindAgent("bad-id") && !launcher::LaunchAgent("bad-id", {}).ok, "unknown tool");
    cmd = launcher::PrepareCommand(base + L".exe", L"\"x;y\"", &error);
    s.Check(!cmd.useTerminal && cmd.arguments == L"\"x;y\"", "avoid WT command separators");
    out = s.Finish();
}

void TestExec(TestCase& out) {
    Suite s("exec.jobs");
    const auto command = proc::QuoteArg(Paths::ExePath()) + L" --state-dir " +
                         proc::QuoteArg(Paths::StateDir()) + L" selftest --fixture-";
    const auto scoped = proc::QuoteArg(Paths::ExePath()) + L" --channel qa_fixture --state-dir " +
                        proc::QuoteArg(Paths::StateDir()) + L" selftest --fixture-streams";
    auto result = proc::RunCapture(scoped, L"", 10000);
    s.Check(result.started && result.exitCode == 37 && result.output == "中文" && result.error == "诊断",
            "channel-scoped fixture captures UTF-8 stdout/stderr and exit code");
    result = proc::RunCapture(scoped + L" --fixture-watch", L"", 5000);
    s.Check(result.started && result.exitCode == 2 && result.output.empty() && !result.timedOut,
            "ambiguous fixture request fails without starting the suite");
    result = proc::RunShell(L"echo alpha & echo beta 1>&2", L"", 5000);
    s.Check(result.output.find("alpha") != std::string::npos && result.error.find("beta") != std::string::npos,
            "shell capture");
    result = proc::RunCapture(command + L"sleep", L"", 80);
    s.Check(result.started && result.timedOut && result.elapsedMs < 4000, "timeout is bounded");

    proc::CapturedChild fallback;
    std::string error;
    const bool started = fallback.Start(command + L"sleep", L"", false, &error, false);
    s.Check(started && !fallback.HasJob(), "start process without nested jobs");
    if (started) {
        std::stop_source cancel;
        cancel.request_stop();
        result = fallback.Wait(15000, cancel.get_token(), [](bool, std::string_view) {});
        s.Check(result.cancelled && result.exitCode == 1 && result.elapsedMs < 4000, "process-only cancellation");
    }

    seat::ExecJobs jobs;
    auto start = [&](const wchar_t* kind) {
        Json job = jobs.Start(command + kind, L"", &error);
        s.Check(!job.str("id").empty(), "async start " + WideToUtf8(kind) + " " + error);
        return job.str("id");
    };
    const auto sleeping = start(L"sleep");
    const auto streams = start(L"streams");
    std::string output, err;
    Json chunk;
    const uint64_t end = NowMs() + 8000;
    do {
        chunk = jobs.Read(streams, 500, 4);
        output += chunk.str("output");
        err += chunk.str("error");
    } while ((chunk.boolVal("running") || chunk.boolVal("hasMore")) && NowMs() < end);
    s.Check(output == "中文" && err == "诊断" && chunk.intVal("exitCode") == 37, "chunk boundaries and parallel EOF");
    const auto elapsed = chunk.intVal("elapsedMs");
    s.Check(jobs.Cancel(sleeping), "cancel live job");
    Json done = jobs.Read(sleeping, 4000, 1024);
    s.Check(done.boolVal("cancelled") && !done.boolVal("running"), "cancel terminates the worker");
    s.Check(jobs.Read(streams, 0, 4).intVal("elapsedMs") == elapsed, "elapsed time stops on exit");
    s.Check(!jobs.Cancel("missing") && jobs.Read("missing", 1, 4).isNull(), "missing job reported");

    const auto large = start(L"large");
    const auto until = NowMs() + 15000;
    for (;;) {
        auto list = jobs.List();
        if (list.empty() || !list.asArray().back().boolVal("running") || NowMs() >= until) break;
        Sleep(10);
    }
    const auto bounded = jobs.Read(large, 0, 1024);
    s.Check(!bounded.boolVal("running") && bounded.boolVal("truncated") && bounded.boolVal("hasMore") &&
            bounded.str("output").size() == 1024 && bounded.str("error").size() == 1024, "bounded streams");
    jobs.CancelAll();
    s.Check(jobs.List().empty(), "shutdown drains retained jobs");
    out = s.Finish();
}

bool SavePreview(IWICImagingFactory* wic, IWICBitmap* bitmap, const std::wstring& path) {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    return SUCCEEDED(wic->CreateStream(stream.put())) &&
           SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put())) &&
           SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
           SUCCEEDED(encoder->CreateNewFrame(frame.put(), nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
           SUCCEEDED(frame->WriteSource(bitmap, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

bool CheckThemedShortcut() {
    namespace icons = daemon::icons;
    const auto dir = std::filesystem::path(Paths::StateDir()) / Utf8ToWide("icons-" + RandomHex(12));
    if (!EnsureDir(Paths::StateDir()) || !CreateDirectoryW(dir.c_str(), nullptr)) return false;
    const auto link = (dir / L"AstraDesk.lnk").wstring();
    const auto exe = Paths::ExePath();
    ScopeExit clean([&] {
        DeleteFileW(link.c_str());
        RemoveDirectoryW(dir.c_str());
    });
    if (icons::UpdateShortcut(link, exe, true) || FileExists(link)) return false;
    auto write = [&](const std::wstring& icon) {
        ComPtr<IShellLinkW> shell;
        ComPtr<IPersistFile> file;
        return SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(shell.put()))) &&
               SUCCEEDED(shell.As(file)) && SUCCEEDED(shell->SetPath(exe.c_str())) &&
               SUCCEEDED(shell->SetArguments(L"--hidden")) && SUCCEEDED(shell->SetIconLocation(icon.c_str(), 0)) &&
               SUCCEEDED(file->Save(link.c_str(), TRUE));
    };
    auto check = [&](int expected) {
        ComPtr<IShellLinkW> shell;
        ComPtr<IPersistFile> file;
        std::wstring path(32768, L'\0');
        wchar_t args[32]{};
        int index = -1;
        return SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(shell.put()))) &&
               SUCCEEDED(shell.As(file)) && SUCCEEDED(file->Load(link.c_str(), STGM_READ)) &&
               SUCCEEDED(shell->GetIconLocation(path.data(), static_cast<int>(path.size()), &index)) &&
               index == expected && !_wcsicmp(path.c_str(), exe.c_str()) &&
               SUCCEEDED(shell->GetArguments(args, _countof(args))) && !wcscmp(args, L"--hidden");
    };
    const auto cached = (dir / L"{77970971-B6DB-4D35-B334-201C76ABE460}" / L"AstraDesk.ico").wstring();
    return write(cached) && !icons::UpdateShortcut(link, exe + L".other", true) &&
           icons::UpdateShortcut(link, exe, true) && check(1) && !icons::UpdateShortcut(link, exe, true) &&
           icons::UpdateShortcut(link, exe, false) && check(0) &&
           write((dir / L"custom.ico").wstring()) && !icons::UpdateShortcut(link, exe, true);
}

void TestUi(TestCase& out, bool save) {
    Suite s("ui.layout");
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const auto previous = i18n::Current();
    ScopeExit cleanup([&] {
        i18n::Set(previous);
        if (SUCCEEDED(co)) CoUninitialize();
    });
    ComPtr<IWICImagingFactory> wic;
    ComPtr<ID2D1Factory> d2d;
    s.Check(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(wic.put()))) &&
                SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.put())), "WIC/Direct2D");
    s.Check(CheckThemedShortcut(), "shortcut icon switching, launch arguments and user overrides");
    s.Check(daemon::Ui::CheckNativeFrame(), "native frame, icons, flyouts, minimize, close to tray and viewer at 100-200% DPI");
    struct Scene { const char* name; const char* state; UINT w, h; bool details; float dpi = 96; bool popup = false; };
    constexpr Scene scenes[] = {{"home", "stopped", 1024, 640, false}, {"small", "stopped", 844, 521, true},
                                {"live", "ready", 844, 521, false}, {"control", "ready", 1266, 783, true, 144},
                                {"wide", "ready", 1250, 760, false},
                                {"locked", "ready", 1375, 875, false, 120}, {"blocked", "error", 844, 521, true},
                                {"bottom", "stopped", 844, 521, true}, {"reconnect", "detached", 1000, 660, true},
                                {"busy", "stopped", 1024, 640, false}, {"busy-small", "error", 844, 521, true},
                                {"unknown", "stopped", 844, 521, false}, {"pending", "stopped", 844, 521, false},
                                {"auth", "logon-error", 1000, 690, false}, {"dark", "stopped", 1024, 640, false},
                                {"mcp", "stopped", 412, 458, false, 96, true},
                                {"mcp-read", "stopped", 515, 573, false, 120, true},
                                {"mcp-dark", "ready", 412, 458, false, 96, true}, {"medium", "ready", 1100, 675, false},
                                {"busy-dark", "stopped", 1746, 1112, false, 144},
                                {"live-dark", "ready", 1166, 773, false}, {"control-dark", "ready", 1166, 773, false},
                                {"signing", "signing-in", 882, 560, false},
                                {"stop", "ready", 400, 182, false, 96, true},
                                {"stop-dark", "ready", 400, 182, false, 96, true},
                                {"quit-dark", "ready", 600, 273, false, 144, true},
                                {"display-dark", "ready", 344, 424, false, 96, true},
                                {"display", "stopped", 430, 478, false, 120, true},
                                {"portrait", "ready", 931, 1032, false},
                                {"settings", "stopped", 412, 458, false, 96, true},
                                {"settings-dark", "ready", 618, 687, false, 144, true},
                                {"stopping", "stopping", 1024, 640, false},
                                {"stopping-dark", "stopping", 760, 480, false},
                                {"starting-dark", "starting", 1024, 640, false},
                                {"control-wide", "ready", 1024, 640, false},
                                {"compact-dark", "ready", 1720, 1120, false, 192},
                                {"tray-dark", "ready", 274, 228, false, 96, true},
                                {"minimum", "ready", 760, 480, false},
                                {"guide-small", "stopped", 760, 480, false},
                                {"rail-dark", "stopped", 1024, 640, false},
                                {"rail-details", "stopped", 950, 600, true, 120},
                                {"clients", "stopped", 760, 480, false},
                                {"clients-dark", "stopped", 1536, 960, false, 144},
                                {"rail-clients", "stopped", 1520, 960, false, 192}};
    if (s.ok()) for (const auto lang : {i18n::Lang::Zh, i18n::Lang::En}) {
        i18n::Set(lang);
        for (const auto& scene : scenes) {
            const std::string name = std::format("ui-{}-{}", i18n::Code(lang), scene.name);
            ComPtr<IWICBitmap> bitmap;
            ComPtr<ID2D1RenderTarget> target;
            const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), scene.dpi, scene.dpi);
            if (FAILED(wic->CreateBitmap(scene.w, scene.h, GUID_WICPixelFormat32bppPBGRA,
                                         WICBitmapCacheOnLoad, bitmap.put())) ||
                FAILED(d2d->CreateWicBitmapRenderTarget(bitmap.Get(), props, target.put()))) {
                s.Check(false, name + " create bitmap");
                continue;
            }
            daemon::UiModel model;
            model.english = lang == i18n::Lang::En;
            model.version = kVersionA;
            model.state = scene.state;
            model.stateLabel = i18n::Tr(("state." + model.state).c_str());
            if (std::string_view(scene.name) == "stopping-dark") {
                model.logoffAccepted = true;
                model.stopSeconds = 16;
                model.preferences.animations = false;
            }
            model.connected = model.state == "ready";
            model.locked = std::string_view(scene.name) == "locked";
            // A lock notification can precede the callback that clears local control.
            model.control = model.locked || std::string_view(scene.name).starts_with("control");
            model.hostStatus = i18n::Tr(model.locked ? "v.locked" : "v.unlocked");
            model.displayText = model.startupText = i18n::Fmt("display.summary", 1920, 1080, 100);
            model.guardText = i18n::Tr("v.enabled");
            model.channel = "default";
            model.leaseText = i18n::Tr("v.none");
            const std::string_view sceneId(scene.name);
            model.preferences.compactSidebar = sceneId.starts_with("rail-");
            model.theme = sceneId.ends_with("dark") ? "dark" : "light";
            model.slot = sceneId.starts_with("busy") ? "other" : sceneId == "unknown" ? "unknown" : "empty";
            model.childId = model.slot == "other" ? 26 : 0;
            model.sessionId = model.connected || model.state == "detached" ? 18 : 0;
            if (model.sessionId) model.seatDesktop = "interactive";
            model.doctorReady = sceneId != "pending";
            model.doctorOk = sceneId != "blocked";
            model.doctorFailures = model.doctorOk ? 0 : 1;
            model.doctorWarnings = 1;
            model.doctorChecks.push_back({"warn", i18n::Tr("doctor.gpu.name"), i18n::Tr("doctor.gpu.warn"), ""});
            model.logPath = "C:\\Users\\Example\\AppData\\Local\\AstraDesk\\astradesk.log";
            model.user = "Example";
            model.daemonPid = 8040;
            daemon::Ui ui;
            const bool layout = scene.popup ? ui.RenderFlyoutPreview(model, target.Get(), sceneId) :
                ui.RenderPreview(model, target.Get(), scene.details, sceneId == "bottom", sceneId.find("clients") != std::string_view::npos);
            s.Check(layout,
                    name + " layout & hit targets");
            target.Reset();
            std::vector<BYTE> pixels(scene.w * scene.h * 4);
            const bool copied = SUCCEEDED(bitmap->CopyPixels(nullptr, 4 * scene.w,
                                                            static_cast<UINT>(pixels.size()), pixels.data()));
            size_t dark = 0, light = 0;
            for (size_t i = 0; i < pixels.size(); i += 4) {
                if (!pixels[i + 3]) continue;
                dark += pixels[i + 1] < 130;
                light += pixels[i + 1] > 170;
            }
            const size_t threshold = scene.popup ? 80 : 500;
            s.Check(copied && dark > threshold && light > threshold, name + " painted with contrast");
            if (!scene.popup && model.connected && copied) {
                // Sample the unlabelled left edge inside the pill, away from the icon.
                const auto x = static_cast<UINT>(115 * scene.dpi / 96);
                const auto y = static_cast<UINT>(20 * scene.dpi / 96);
                const BYTE* bg = &pixels[(y * scene.w + x) * 4];
                const bool blue = bg[0] > 210 && bg[1] > 80 && bg[2] < 50;
                const bool gray = bg[0] == bg[1] && bg[1] == bg[2] && bg[0] > 45 && bg[0] < 248;
                s.Check(bg[3] == 255 && (model.control && !model.locked ? blue : gray),
                        name + " control indicator follows actual input state");
            }
            if (save) s.Check(SavePreview(wic.Get(), bitmap.Get(), Paths::StateDir() + L"\\" + Utf8ToWide(name) + L".png"),
                              name + " write PNG");
        }
    }
    out = s.Finish();
}

void TestPixels(TestCase& out) {
    Suite s("capture.pixels");
    Json req{{"points", Json::array({Json{{"x", 7}, {"y", 10}, {"rgb", "#02a020"}},
                                     Json{{"x", 6}, {"y", 9}},
                                     Json{{"x", 8}, {"y", 10}, {"rgb", "11CDFF"}}})},
             {"tolerance", 2}, {"waitMs", 500}};
    const auto batch = capture::PixelBatch::Parse(req);
    s.Check(batch && batch->CaptureOptions().region == capture::Region{6, 9, 3, 2} &&
            !batch->CaptureOptions().cursor, "smallest enclosing region, no cursor");
    std::array<uint8_t, 4 * 3 * 4> pixels{};
    const capture::Region buffer{5, 8, 4, 3};
    for (const auto [i, b, g, red] : {std::array{5, 16, 8, 1}, std::array{10, 32, 158, 4}, std::array{11, 252, 205, 17}}) {
        pixels[4 * i] = static_cast<uint8_t>(b);
        pixels[4 * i + 1] = static_cast<uint8_t>(g);
        pixels[4 * i + 2] = static_cast<uint8_t>(red);
    }
    int calls = 0;
    auto sample = [&](capture::PixelBatch& query, uint32_t eventWait) {
        ++calls;
        if (calls == 2 && eventWait) pixels[44] = 253;
        capture::Result frame;
        frame.ok = query.Sample(pixels, buffer);
        frame.screenWidth = 1366;
        frame.screenHeight = 768;
        frame.method = "dxgi";
        return frame;
    };
    auto active = [] { return true; };
    auto response = capture::ReadPixels(req, active, sample);
    auto& result = response["result"];
    const auto& values = result["points"].asArray();
    s.Check(IsOk(response) && calls == 2 && result.boolVal("matched") && !result.boolVal("timedOut") &&
            !result.contains("data") && result.intVal("samples") == 2 && values.size() == 3 &&
            values[0].str("rgb") == "#049E20" && values[0].boolVal("matched") &&
            values[1].str("rgb") == "#010810" && !values[1].contains("matched") && values[2].boolVal("matched"),
            "same-frame tolerance, BGRA conversion and physical origins");
    req["waitMs"] = 12;
    req["tolerance"] = 1;
    auto expired = capture::ReadPixels(req, active, sample);
    s.Check(IsOk(expired) && expired["result"].boolVal("timedOut") && !expired["result"].boolVal("matched"),
            "color mismatch times out with last sample");
    int probes = 0;
    auto probe = [&](capture::PixelBatch& query, uint32_t wait) {
        ++probes;
        s.Check(wait == 0 && query.CaptureOptions().region == capture::Region{0, 0, 1, 1} &&
                !query.CaptureOptions().cursor, "probe requests only one raw pixel");
        capture::Result frame;
        frame.ok = query.Sample(std::array<uint8_t, 4>{5, 7, 9, 255}, {0, 0, 1, 1});
        frame.method = "gdi";
        frame.screenWidth = 1920;
        frame.screenHeight = 1080;
        return frame;
    };
    const auto health = capture::ProbeReadback(active, probe);
    s.Check(health.boolVal("ok") && health.str("method") == "gdi" && health.intVal("screenWidth") == 1920 &&
            !health.contains("points") && !health.contains("data") && health.size() == 5, "probe exposes no pixels");
    s.Check(capture::ProbeReadback([] { return false; }, probe).str("errorCode") == "seat_desktop_inactive" &&
            probes == 1, "inactive seat is never sampled");
    s.Check(capture::ProbeReadback(active, [](auto&, uint32_t) { return capture::Result{}; }).str("errorCode")
            == "capture_failed", "probe reports unavailable backend");
    auto denied = capture::ReadPixels(req, [] { return false; }, sample);
    s.Check(denied.str("errorCode") == "seat_desktop_inactive", "inactive desktop returns no colors");
    if (batch) {
        auto query = *batch;
        s.Check(!query.Sample(std::span(pixels).first(47), buffer) &&
                !query.Sample(pixels, {6, 10, 4, 3}), "truncated or displaced buffer");
    }
    Json points = Json::array({Json{{"x", 0}, {"y", 0}}});
    s.Check(!capture::PixelBatch::Parse(Json{{"points", points}, {"waitMs", 1}}), "wait requires a target");
    s.Check(!capture::PixelBatch::Parse(Json{{"points", Json::array()}}), "no empty query");
    for (const auto& color : {"-00000", "#xyzxyz", "red", "#FFFFFF00", " #ffeeaa", "AA00FF!"}) {
        req["points"].asArray()[0]["rgb"] = color;
        s.Check(!capture::PixelBatch::Parse(req), "reject invalid RGB");
    }
    Json large = Json::array({Json{{"x", 0}, {"y", 0}}, Json{{"x", 8191}, {"y", 8191}}});
    s.Check(!capture::PixelBatch::Parse(Json{{"points", large}}), "bound sparse readback area");
    for (int i = 0; i < 63; ++i) points.push(Json{{"x", i}, {"y", 0}});
    s.Check(capture::PixelBatch::Parse(Json{{"points", points}}).has_value(), "accept 64 points");
    points.push(Json{{"x", 1}, {"y", 1}});
    s.Check(!capture::PixelBatch::Parse(Json{{"points", points}}), "reject 65 points");
    out = s.Finish();
}

void TestCapture(TestCase& out) {
    Suite s("capture.frames");
    const auto check = bench::Readback(2, true);
    s.Check(check.boolVal("ok"), "readback: " + ErrorOf(check));
    const auto co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ScopeExit done([&] { if (SUCCEEDED(co)) CoUninitialize(); });
    capture::FrameEncoder encoder;
    capture::Options opts;
    opts.cursor = false;
    constexpr int w = 160, h = 90;
    std::vector<uint8_t> bgra(w * h * 4);
    for (int i = 0; i < w * h; ++i) {
        bgra[4 * i] = static_cast<uint8_t>(i % w);
        bgra[4 * i + 1] = static_cast<uint8_t>(i / w);
        bgra[4 * i + 2] = static_cast<uint8_t>(i * 213);
        bgra[4 * i + 3] = 255;
    }
    opts.region = capture::Region{11, 23, 80, 60};
    auto first = encoder.Encode(bgra, w, h, opts);
    s.Check(first.ok && !first.frameId.empty() && first.width == 80 && first.height == 60 &&
            !first.unchanged && !first.bytes.empty(), "PNG crop: " + first.error);
    {
        capture::FrameEncoder cropped;
        const capture::Region box{7, 21, 91, 65};
        std::vector<uint8_t> roi;
        for (int row = 0; row < box.height; ++row) {
            const auto start = bgra.begin() + 4 * ((box.y + row) * w + box.x);
            roi.insert(roi.end(), start, start + box.width * 4);
        }
        auto encoded = cropped.EncodeRegion(roi, box, w, h, opts);
        s.Check(encoded.ok && encoded.bytes == first.bytes && encoded.source == *opts.region &&
                encoded.screenWidth == w && encoded.screenHeight == h, "cropped buffer preserves pixels and origin");
        auto repeat = opts;
        repeat.ifFrame = encoded.frameId;
        s.Check(cropped.Encode(bgra, w, h, repeat).unchanged, "cached crop from a full buffer");
        s.Check(!cropped.EncodeRegion(roi, {12, 22, 91, 65}, w, h, opts).ok &&
                !cropped.EncodeRegion(roi, {INT_MAX, 2, 91, 65}, w, h, opts).ok, "invalid region bounds");
    }
    ComPtr<IWICImagingFactory> wic;
    s.Check(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(wic.put()))), "WIC decoder factory");
    auto decode = [&](capture::Result& encoded) {
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        std::vector<uint8_t> pixels(static_cast<size_t>(encoded.width) * encoded.height * 4);
        UINT width = 0, height = 0;
        if (!encoded.ok || !wic || FAILED(wic->CreateStream(stream.put())) ||
            FAILED(stream->InitializeFromMemory(encoded.bytes.data(), static_cast<DWORD>(encoded.bytes.size()))) ||
            FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, decoder.put())) ||
            FAILED(decoder->GetFrame(0, frame.put())) || FAILED(frame->GetSize(&width, &height)) ||
            width != static_cast<UINT>(encoded.width) || height != static_cast<UINT>(encoded.height) ||
            FAILED(wic->CreateFormatConverter(converter.put())) ||
            FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                          nullptr, 0, WICBitmapPaletteTypeCustom)) ||
            FAILED(converter->CopyPixels(nullptr, 4 * width, static_cast<UINT>(pixels.size()), pixels.data())))
            pixels.clear();
        return pixels;
    };
    auto decoded = decode(first);
    s.Check(!decoded.empty() && decoded[0] == 11 && decoded[1] == 23 && decoded[3] == 255,
            "decoded PNG origin matches selected region");
    opts.ifFrame = first.frameId;
    bgra[0] ^= 1;
    const auto same = encoder.Encode(bgra, w, h, opts);
    s.Check(same.ok && same.baselineMatched && same.unchanged && same.bytes.empty() && same.frameId == first.frameId,
            "changes outside crop skip encoding");
    const auto active = [] { return true; };
    int calls = 0;
    auto changed = capture::ReadUntilChange(500, [&](uint32_t eventWait) {
        if (++calls == 2 && eventWait > 0 && eventWait <= 50)
            bgra[4 * ((23 + 59) * w + 11 + 79)] ^= 1;
        auto sample = encoder.Encode(bgra, w, h, opts);
        sample.method = "dxgi";
        return sample;
    }, active);
    s.Check(changed.ok && changed.samples == 2 && changed.baselineMatched && !changed.unchanged &&
                changed.frameId != first.frameId && !changed.bytes.empty(),
            "one bit changed at bottom right");
    opts.ifFrame = changed.frameId;
    auto timeout = capture::ReadUntilChange(12, [&](uint32_t) {
        return encoder.Encode(bgra, w, h, opts);
    }, active);
    s.Check(timeout.ok && timeout.unchanged && timeout.bytes.empty() && timeout.elapsedMs >= 12 &&
                timeout.frameId == changed.frameId, "unchanged ROI expires with metadata only");
    bool connected = true;
    auto interrupted = capture::ReadUntilChange(1000, [&](uint32_t) {
        connected = false;
        return changed;
    }, [&] { return connected; });
    s.Check(interrupted.interrupted && !interrupted.ok && interrupted.bytes.empty(), "discard late data on desktop loss");
    auto cleared = capture::ReadUntilChange(1000, [&](uint32_t) {
        capture::ReleaseCache();
        return changed;
    }, active);
    s.Check(cleared.interrupted && !cleared.ok && cleared.bytes.empty(), "abort on cache revocation");
    opts.maxWidth = 32;
    auto resized = encoder.Encode(bgra, w, h, opts);
    s.Check(resized.ok && !resized.baselineMatched && !resized.unchanged && resized.width == 32 && resized.height == 24, "rescale after crop");
    opts.ifFrame = resized.frameId;
    encoder.Clear();
    s.Check(!encoder.Encode(bgra, w, h, opts).unchanged, "expired frame requires a fresh image");
    opts.region.reset();
    opts.maxWidth = 0;
    opts.format = "jpg";
    opts.quality = 10;
    auto lo = encoder.Encode(bgra, w, h, opts);
    opts.quality = 95;
    auto hi = encoder.Encode(bgra, w, h, opts);
    s.Check(lo.ok && hi.ok && lo.bytes.size() < hi.bytes.size() && hi.bytes[0] == 0xff &&
            hi.bytes[1] == 0xd8 && hi.format == "jpeg", "JPEG quality: " + hi.error);
    opts.format = "bmp";
    const auto bmp = encoder.Encode(bgra, w, h, opts);
    s.Check(bmp.ok && bmp.bytes.size() > 2 && bmp.bytes[0] == 'B' && bmp.bytes[1] == 'M', "BMP capture");
    // Exercise unaligned pixel strips, odd last rows and the 2x downsampling tail.
    for (int width : {1, 3, 14, 16, 17, 63, 78, 159}) {
        opts.region = capture::Region{1, 5, width, 67};
        std::vector<uint8_t> expected;
        for (int y = 5; y < 72; ++y) {
            auto start = bgra.begin() + 4 * (w * y + 1);
            expected.insert(expected.end(), start, start + width * 4);
        }
        for (auto format : {"png", "bmp", "jpeg"}) {
            opts.format = format;
            opts.maxWidth = 0;
            auto shot = encoder.Encode(bgra, w, h, opts);
            auto actual = decode(shot);
            s.Check(actual.size() == expected.size() && (opts.format == "jpeg" || actual == expected),
                    std::format("{} at {} x 67: {}", format, width, shot.error));
        }
        if (width % 2) continue;
        opts.format = "png";
        opts.region->height = 66;
        opts.maxWidth = width / 2;
        auto half = encoder.Encode(bgra, w, h, opts);
        auto actual = decode(half);
        bool match = actual.size() == static_cast<size_t>(width * 66);
        for (int y = 0; match && y < 33; ++y) {
            for (int x = 0; match && x < width / 2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    const auto i = 4 * (2 * y * width + 2 * x) + c;
                    const auto sum = expected[i] + expected[i + 4] + expected[i + 4 * width] + expected[i + 4 * width + 4];
                    if (actual[4 * (y * (width / 2) + x) + c] != (sum + 2) / 4) match = false;
                }
            }
        }
        s.Check(match, std::format("half-size box filter, width {}", width));
        for (auto format : {"bmp", "jpeg"}) {
            opts.format = format;
            const auto strips = encoder.Encode(bgra, w, h, opts);
            auto reference = opts;
            reference.maxWidth = 0;
            reference.region.reset();
            const auto direct = encoder.Encode(actual, width / 2, 33, reference);
            s.Check(strips.ok && direct.ok && strips.bytes == direct.bytes,
                    std::format("{} half-size strips match full encoding at width {}", format, width));
        }
    }
    opts.region = capture::Region{120, 0, 41, 1};
    s.Check(!encoder.Encode(bgra, w, h, opts).ok, "refuse out-of-bounds crop");
    opts.region = capture::Region{-1, 0, 10, 10};
    s.Check(!encoder.Encode(bgra, w, h, opts).ok, "refuse negative crop");
    opts.region.reset();
    s.Check(!encoder.Encode(bgra, w, h + 1, opts).ok, "reject truncated BGRA");
    out = s.Finish();
}

void TestStop(TestCase& out) {
    Suite s("host.stop");
    using daemon::StopOutcome;
    int probes = 0;
    auto lateHost = [&] {
        precond::ExistingSeat seat;
        seat.present = true;
        seat.sessionId = 42;
        seat.ours = ++probes >= 3;
        seat.hostPid = seat.ours ? 71 : 0;
        return seat;
    };
    auto wait = [](int) { return true; };
    s.Check(daemon::VerifyStopHost(42, 0, lateHost, wait) == 71 && probes == 3,
            "stop during launch waits for a verified identity");
    s.Check(!daemon::VerifyStopHost(42, 72, lateHost, wait) && probes == 4 &&
                !daemon::VerifyStopHost(43, 0, lateHost, wait) && probes == 5,
            "never retry a known wrong host or different session");
    probes = 0;
    s.Check(!daemon::VerifyStopHost(42, 0, lateHost, [](int) { return false; }) && probes == 1,
            "shutdown interrupts an identity retry");
    probes = 0;
    s.Check(!daemon::VerifyStopHost(42, 71, lateHost, wait) && probes == 2,
            "an established host gets one retry before failing closed");
    // Virtual clock. The real failure first timed out at 10s, lost RDP at
    // 16s and only reached stopped at 34s. Never touch a live child here.
    auto replay = [&](uint64_t goneMs, uint64_t hostLostMs, bool accepted, uint64_t shutdownMs,
                      StopOutcome expected, int requests, int checks) {
        uint64_t ms = 0;
        int submitted = 0, verified = 0;
        const auto result = daemon::StopTrackedSession(
            [&] { return ms >= goneMs; },
            [&] { ++verified; return ms < hostLostMs; },
            [&] { ++submitted; return accepted; },
            [&] { return ms; },
            [&](int delay) { ms += delay; return ms < shutdownMs; });
        s.Check(result == expected && submitted == requests && verified == checks,
                std::format("logoff timeline gone={} hostLost={} accepted={} shutdown={}", goneMs, hostLostMs, accepted, shutdownMs));
        if (result == StopOutcome::Stopped)
            s.Check(ms >= goneMs && ms - goneMs < (ms <= 60000 ? 150u : 1000u), "finish on first confirmation");
    };
    replay(0, 0, false, 5000, StopOutcome::Stopped, 0, 0);
    replay(450, 1, true, 5000, StopOutcome::Stopped, 1, 1);
    replay(34439, 16449, true, 90000, StopOutcome::Stopped, 1, 1);
    replay(61234, 8000, true, 90000, StopOutcome::Stopped, 1, 2);
    replay(90000, 90000, true, 95000, StopOutcome::StillRunning, 1, 2);
    replay(90000, 0, true, 95000, StopOutcome::Unverified, 0, 1);
    replay(90000, 90000, false, 95000, StopOutcome::Refused, 1, 1);
    replay(90000, 1, true, 20000, StopOutcome::Shutdown, 1, 1);
    out = s.Finish();
}

void TestContinuity(TestCase& out) {
    Suite s("host.continuity");
    for (const auto& failure : ViewerReplay::Run()) s.Check(false, failure);
    using daemon::LocalInputAllowed;
    s.Check(LocalInputAllowed(true, true, false, true), "local control on the visible viewer");
    s.Check(!LocalInputAllowed(true, true, true, true), "a lock always blocks local input");
    s.Check(!LocalInputAllowed(false, true, false, true), "unlock never takes over control");
    s.Check(!LocalInputAllowed(true, false, false, true), "hidden viewer stays read-only");
    s.Check(!LocalInputAllowed(true, true, false, false), "detached viewer stays read-only");
    s.Check(wts::CurrentDesktopReceivesInput().has_value(), "can query thread desktop without switching it");
    daemon::SeatAccess access;
    s.Check(access.State(false, 1) == "offline" && access.State(true, 1) == "pending", "awaiting first sample");
    access.sampled = 1000;
    s.Check(access.State(true, 1001) == "unknown", "do not invent input availability");
    access.inputActive = true;
    s.Check(access.State(true, 3000) == "interactive", "child can receive input independently of parent lock");
    access.locked = true;
    s.Check(access.State(true, 3000) == "locked", "child lock overrides active desktop");
    access.locked = false;
    access.inputActive = false;
    s.Check(access.State(true, 3000) == "inactive", "other desktop has input");
    s.Check(access.State(true, 13001) == "stale" && access.State(false, 13001) == "offline", "expire stale data");
    for (int connection : {-1, 0, 1, 2}) {
        for (int mask = 0; mask < 8; ++mask) {
            const bool allowed = connection == 1 && mask == 7;
            s.Check(daemon::CanResumeViewer(mask & 1, mask & 2, connection, mask & 4) == allowed,
                    "recovery needs proof of ownership, a new sample and login");
            s.Check(daemon::MayRestartHost(mask & 1, connection, mask & 2, 42, (mask & 4) ? 42 : 43) == allowed,
                    "host recovery is restricted to the same live child");
        }
    }
    s.Check(!daemon::MayRestartHost(true, 1, true, 42, std::nullopt), "unknown child cannot be claimed");

    daemon::ViewerRetry retry;
    retry.Detached(1000);
    s.Check(!retry.CanTry(1999, true, false, 0), "brief detach grace period");
    s.Check(!retry.CanTry(2000, false, false, 0), "no reconnect to unverified child");
    s.Check(!retry.CanTry(2000, true, true, 0), "explicit stop wins");
    for (const int connection : {-1, 1, 2}) {
        s.Check(!retry.CanTry(2000, true, false, connection, true) &&
                !retry.CanTry(2000, true, false, connection), "never tear down active or unknown control");
    }
    s.Check(retry.CanTry(2000, true, false, 0), "live locked seat may silently reconnect");
    retry.Started(4000);
    s.Check(!retry.CanTry(5000, true, false, 0, true), "one outstanding connect");
    s.Check(!retry.TimedOut(23999) && retry.TimedOut(24000), "hung viewer has a deadline");
    retry.Detached(24000);
    s.Check(!retry.CanTry(25999, true, false, 0) && retry.CanTry(26000, true, false, 0),
            "failed attempts back off");
    uint64_t now = 26000;
    for (int i = 0; i < 1000; ++i) {
        retry.Started(now);
        retry.Detached(now + 100);
        now += 15100;
        if (!retry.CanTry(now, true, false, 0)) { s.Check(false, "unlimited reconnects with capped delay"); break; }
    }
    retry.Reset(now);
    s.Check(retry.CanTry(now, true, false, 0), "unlock or resume can expedite recovery");
    retry.Detached(now, true);
    s.Check(retry.CanTry(now, true, false, 0) && !retry.CanTry(now, false, false, 0) &&
                !retry.CanTry(now, true, true, 0) && !retry.CanTry(now, true, false, 2),
            "driver failure can use the first heartbeat but must verify the idle viewer");
    retry.Started(now);
    retry.Detached(now + 50, true);
    s.Check(!retry.CanTry(now + 2049, true, false, 0) && retry.CanTry(now + 2050, true, false, 0),
            "driver errors during reconnect retain exponential backoff");
    retry.Reset(now + 3000);
    retry.Detached(now + 4000, true);
    s.Check(!retry.CanTry(now + 4000, true, false, 0), "repeated driver errors cannot loop rapidly");
    retry.Reset(now + 20000);
    retry.Detached(now + 20000, true);
    s.Check(retry.CanTry(now + 20000, true, false, 0), "later driver failure can recover without grace period");
    out = s.Finish();
}

// ---------------------------------------------------------------- named pipe round trip

void TestPipe(TestCase& out) {
    Suite s("pipe.roundtrip");
    const std::wstring name = L"\\\\.\\pipe\\astradesk-selftest-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                              Utf8ToWide(RandomHex(4));
    PipeServer server;
    std::string err;
    const bool started = server.Start(
        name,
        [](const Json& req, PipePeer caller) {
            if (caller.pid != GetCurrentProcessId() || caller.sessionId != wts::CurrentSessionId() ||
                !caller.SameExecutable()) return MakeError("unexpected client", "wrong_peer");
            const std::string op = req.str("op");
            if (op == "ping") return MakeOk(Json{{"pong", true}});
            if (op == "echo") return MakeOk(req);
            if (op == "padding") {
                const auto n = std::clamp<int64_t>(req.intVal("bytes"), 0, 65536);
                return MakeOk(std::string(static_cast<size_t>(n), 'Z'));
            }
            if (op == "fail") return MakeError("expected failure", "selftest_fail", Json{{"extra", 7}});
            return MakeError(i18n::Fmt("err.unknownOp", op), "unknown_op");
        },
        &err);
    s.Check(started, "PipeServer::Start: " + err);
    if (started) {
        s.Check(server.Running(), "server running");
        s.Check(PipeClient::IsAlive(name, 2000), "IsAlive (ping)");
        const Json echo = PipeClient::Call(name, Json{{"op", "echo"}, {"value", 42}, {"text", "中文"}}, 3000);
        s.Check(IsOk(echo), "echo ok: " + ErrorOf(echo));
        s.Check(echo.find("result") && echo.find("result")->intVal("value", 0) == 42 &&
                    echo.find("result")->str("text") == "中文",
                "echo result");
        s.Check(echo.contains("id"), "response echoes id");
        Json envelope = MakeOk("");
        envelope["id"] = 123;
        const auto overhead = envelope.dump().size() + 1;  // trailing newline
        for (size_t bytes : {4095, 4096, 4097, 8192, 8193, 65536, 65537}) {
            const auto n = bytes - overhead;
            const auto reply = PipeClient::Call(name, Json{{"op", "padding"}, {"bytes", n}, {"id", 123}}, 3000);
            s.Check(IsOk(reply) && reply.intVal("id") == 123 && reply.str("result") == std::string(n, 'Z'),
                    std::format("pipe reply at {}-byte boundary", bytes));
        }
        const std::string large = std::string(65535, 'A') + "中文🪟\"\\" + std::string(1024 * 1024, 'q');
        const Json big = PipeClient::Call(name, Json{{"op", "echo"}, {"text", large}}, 10000);
        s.Check(IsOk(big) && big.find("result") && big.find("result")->str("text") == large,
                "multi-chunk request and response preserve Unicode and escapes");
        const Json spoofed{{"op", "ping"}, {"pid", 1}, {"sessionId", 1}};
        s.Check(IsOk(PipeClient::Call(name, spoofed, 2000)), "JSON cannot override pipe client identity");
        PipePeer serverPeer;
        const auto sid = wts::CurrentSessionId();
        const auto pid = GetCurrentProcessId();
        Json ping{{"op", "ping"}};
        s.Check(IsOk(PipeClient::Call(name, ping, 2000, {pid, sid}, &serverPeer)) &&
                    serverPeer.pid == pid && serverPeer.sessionId == sid, "pipe peer matches kernel PID and session");
        s.Check(PipeClient::Call(name, ping, 2000, {pid + 1, sid}).str("errorCode") == "wrong_peer",
                "reject a replacement pipe server");
        s.Check(PipeClient::Call(name, ping, 2000, {pid, sid + 1}).str("errorCode") == "wrong_peer",
                "reject a different session");
        const Json fail = PipeClient::CallOp(name, "fail", Json::object(), 3000);
        s.Check(!IsOk(fail) && fail.str("errorCode") == "selftest_fail" && fail.intVal("extra", 0) == 7,
                "error envelope: " + fail.dump());
        const Json unknown = PipeClient::CallOp(name, "nope", Json::object(), 3000);
        s.Check(!IsOk(unknown) && unknown.str("errorCode") == "unknown_op", "unknown op");
        server.Stop();
        s.Check(!server.Running(), "server stopped");
    }
    const Json missing = PipeClient::CallOp(name, "echo", Json::object(), 300);
    s.Check(!IsOk(missing) && missing.str("errorCode") == "not_running", "calling a closed pipe reports not_running");
    out = s.Finish();
}

}  // namespace

int Run(const std::vector<std::wstring>& args) {
    // A malformed fixture request must never fall through to the full test suite.
    for (const auto& arg : args) {
        if (arg.starts_with(L"--fixture-")) return args.size() == 1 ? RunFixture(arg) : 2;
    }
    bool json = false;
    bool verbose = false;
    for (const auto& a : args) {
        if (a == L"--json") json = true;
        else if (a == L"--verbose" || a == L"-v") verbose = true;
    }

    using Fn = void (*)(TestCase&);
    const std::pair<const char*, Fn> tests[] = {
        {"i18n", &TestI18n},         {"strings", &TestStrings}, {"json", &TestJson},       {"display", &TestDisplay},
        {"desktop.elements", &TestElements}, {"ai.bridge", &TestBridge},
        {"input.sequence", &TestSequence}, {"setup.safety", &TestSetupSafety},
        {"input.keys", &TestKeys},   {"guard.policy", &TestGuard}, {"settings", &TestSettings}, {"updates", &TestUpdates}, {"pipe.envelope", &TestEnvelope},
        {"capture.frames", &TestCapture}, {"capture.pixels", &TestPixels},
        {"host.continuity", &TestContinuity}, {"host.stop", &TestStop},
        {"exec.jobs", &TestExec}, {"launch.windows", &TestLauncher},
        {"lease", &TestLease},       {"pipe.roundtrip", &TestPipe},
    };

    std::vector<TestCase> results(1);
    const auto uiStarted = NowMs();
    TestUi(results.front(), std::find(args.begin(), args.end(), L"--preview") != args.end());
    results.front().elapsedMs = NowMs() - uiStarted;
    int failed = results.front().ok ? 0 : 1;
    for (const auto& [name, fn] : tests) {
        if (std::find(args.begin(), args.end(), L"--ui-only") != args.end()) break;
        TestCase t;
        t.name = name;
        const auto started = NowMs();
        fn(t);
        t.elapsedMs = NowMs() - started;
        if (!t.ok) failed++;
        results.push_back(std::move(t));
    }

    if (json) {
        Json arr = Json::array();
        for (const auto& t : results) {
            Json j = Json::object();
            j["name"] = t.name;
            j["ok"] = t.ok;
            j["elapsedMs"] = t.elapsedMs;
            Json f = Json::array();
            for (const auto& msg : t.failures) f.push(msg);
            j["failures"] = std::move(f);
            arr.push(std::move(j));
        }
        Json r = Json::object();
        r["ok"] = failed == 0;
        r["total"] = static_cast<int64_t>(results.size());
        r["failed"] = failed;
        r["version"] = kVersionA;
        r["tests"] = std::move(arr);
        con::OutLine(r.dump(2));
        return failed == 0 ? 0 : 1;
    }

    for (const auto& t : results) {
        if (t.ok) {
            con::OutLine(std::format("[ ok ] {}", t.name));
        } else {
            con::OutLine(std::format("[FAIL] {}", t.name));
            for (const auto& msg : t.failures) con::OutLine(std::format("         - {}", msg));
        }
        if (verbose) con::Flush();
    }
    const int passed = static_cast<int>(results.size()) - failed;
    if (failed == 0) {
        con::OutLine(std::format("AstraDesk {} selftest: {}/{} passed.", kVersionA, passed, results.size()));
    } else {
        con::ErrLine(std::format("AstraDesk {} selftest: {}/{} passed, {} failed.", kVersionA, passed, results.size(),
                                 failed));
    }
    return failed == 0 ? 0 : 1;
}

}  // namespace astra::selftest
