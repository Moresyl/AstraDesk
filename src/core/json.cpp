#include "core/json.h"

#include <bit>
#include <charconv>
#if defined(_M_X64)
#include <emmintrin.h>
#endif
#include <cmath>
#include <cstdlib>
#include <unordered_set>

namespace astra {

namespace {

// Common case: ASCII without a control character, quote or backslash.
// Screenshots are almost entirely one such run. x64 guarantees SSE2.
size_t PlainPrefix(std::string_view s) {
    size_t i = 0;
#if defined(_M_X64)
    const auto space = _mm_set1_epi8(' ');
    const auto quote = _mm_set1_epi8('"');
    const auto slash = _mm_set1_epi8('\\');
    while (s.size() - i >= 16) {
        const auto bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s.data() + i));
        const auto escape = _mm_or_si128(_mm_cmpeq_epi8(bytes, quote), _mm_cmpeq_epi8(bytes, slash));
        // The signed comparison also detects high-bit bytes (UTF-8).
        const auto mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(escape, _mm_cmpgt_epi8(space, bytes))));
        if (mask) return i + std::countr_zero(mask);
        i += 16;
    }
#endif
    for (; i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x20 || c >= 0x80 || c == '"' || c == '\\') break;
    }
    return i;
}

void EscapeString(std::string& out, std::string_view s, bool isKey = false) {
    static constexpr char kHex[] = "0123456789abcdef";
    const size_t plain = PlainPrefix(s);
    if (plain >= 1024) out.reserve(out.size() + plain + 256);
    out.push_back('"');
    out.append(s.substr(0, plain));
    s.remove_prefix(plain);
    if (s.empty()) {
        out.push_back('"');
        return;
    }
    // String values are normalized on construction. Keys can also be supplied
    // directly via asObject() and still need validation when serialized.
    std::string clean;
    if (isKey) {
        clean = SanitizeUtf8(s);
        s = clean;
    }
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out.push_back(kHex[c >> 4]);
                    out.push_back(kHex[c & 0x0F]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

}  // namespace

class Json::Parser {
public:
    Parser(std::string_view text, std::string* error) : s_(text), err_(error) {}

    std::optional<Json> Parse() {
        SkipWs();
        auto value = ParseValue(0);
        if (!value) return std::nullopt;
        SkipWs();
        if (pos_ != s_.size()) {
            Fail("trailing characters after JSON value");
            return std::nullopt;
        }
        return value;
    }

private:
    std::string_view s_;
    size_t pos_ = 0;
    std::string* err_ = nullptr;
    bool failed_ = false;

    void Fail(std::string message) {
        if (failed_) return;
        failed_ = true;
        if (err_ && err_->empty()) *err_ = std::format("{} (offset {})", message, pos_);
    }

    bool Match(std::string_view literal) {
        if (s_.substr(pos_, literal.size()) == literal) {
            pos_ += literal.size();
            return true;
        }
        return false;
    }

    void SkipWs() {
        while (pos_ < s_.size()) {
            char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    std::optional<Json> ParseValue(int depth) {
        if (failed_) return std::nullopt;
        if (depth > 64) {
            Fail("JSON nesting is too deep");
            return std::nullopt;
        }
        SkipWs();
        if (pos_ >= s_.size()) {
            Fail("unexpected end of input");
            return std::nullopt;
        }
        char c = s_[pos_];
        if (c == '{') return ParseObject(depth);
        if (c == '[') return ParseArray(depth);
        if (c == '"') {
            auto v = ParseString();
            if (!v) return std::nullopt;
            // ParseString has already checked the plain ASCII run or sanitized
            // the decoded bytes. Avoid scanning large screenshot strings twice.
            Json value;
            value.type_ = Type::String;
            value.s_ = std::move(*v);
            return value;
        }
        if (c == 't') {
            if (Match("true")) return Json(true);
            Fail("invalid literal");
            return std::nullopt;
        }
        if (c == 'f') {
            if (Match("false")) return Json(false);
            Fail("invalid literal");
            return std::nullopt;
        }
        if (c == 'n') {
            if (Match("null")) return Json();
            Fail("invalid literal");
            return std::nullopt;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber();
        Fail("unexpected character in JSON value");
        return std::nullopt;
    }

    static int HexDigit(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    bool ParseHex4(uint32_t& out) {
        if (pos_ + 4 > s_.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            int d = HexDigit(s_[pos_ + i]);
            if (d < 0) return false;
            v = (v << 4) | static_cast<uint32_t>(d);
        }
        pos_ += 4;
        out = v;
        return true;
    }

    static void AppendUtf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    std::optional<std::string> ParseString() {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            Fail("expected string");
            return std::nullopt;
        }
        ++pos_;
        const auto len = PlainPrefix(s_.substr(pos_));
        std::string out(s_.substr(pos_, len));
        pos_ += len;
        if (pos_ < s_.size() && s_[pos_] == '"') {
            ++pos_;
            return out;
        }
        while (pos_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return SanitizeUtf8(out);
            if (c < 0x20) {
                Fail("unescaped control character in string");
                return std::nullopt;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= s_.size()) {
                Fail("unterminated escape sequence");
                return std::nullopt;
            }
            char e = s_[pos_++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!ParseHex4(cp)) {
                        Fail("invalid \\u escape");
                        return std::nullopt;
                    }
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') {
                            Fail("unpaired high surrogate in \\u escape");
                            return std::nullopt;
                        }
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!ParseHex4(low) || low < 0xDC00 || low > 0xDFFF) {
                            Fail("invalid low surrogate in \\u escape");
                            return std::nullopt;
                        }
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        Fail("unpaired low surrogate in \\u escape");
                        return std::nullopt;
                    }
                    AppendUtf8(out, cp);
                    break;
                }
                default:
                    Fail("invalid escape sequence in string");
                    return std::nullopt;
            }
        }
        Fail("unterminated string");
        return std::nullopt;
    }

    std::optional<Json> ParseNumber() {
        size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) {
            Fail("invalid number");
            return std::nullopt;
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            Fail("invalid number");
            return std::nullopt;
        }
        bool integral = true;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            integral = false;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                Fail("invalid fraction in number");
                return std::nullopt;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            integral = false;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                Fail("invalid exponent in number");
                return std::nullopt;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        std::string_view token = s_.substr(start, pos_ - start);
        if (integral) {
            int64_t v = 0;
            auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), v);
            if (ec == std::errc() && ptr == token.data() + token.size()) return Json(v);
        }
        std::string copy(token);
        char* end = nullptr;
        double d = std::strtod(copy.c_str(), &end);
        if (end != copy.c_str() + copy.size() || !std::isfinite(d)) {
            Fail("number is out of range");
            return std::nullopt;
        }
        return Json(d);
    }

    std::optional<Json> ParseArray(int depth) {
        ++pos_;  // '['
        Json arr = Json::array();
        SkipWs();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return arr;
        }
        for (;;) {
            auto value = ParseValue(depth + 1);
            if (!value) return std::nullopt;
            arr.push(std::move(*value));
            SkipWs();
            if (pos_ >= s_.size()) {
                Fail("unterminated array");
                return std::nullopt;
            }
            if (s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (s_[pos_] == ']') {
                ++pos_;
                return arr;
            }
            Fail("expected ',' or ']' in array");
            return std::nullopt;
        }
    }

    std::optional<Json> ParseObject(int depth) {
        ++pos_;  // '{'
        Json obj = Json::object();
        std::optional<std::unordered_set<std::string>> keys;
        SkipWs();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return obj;
        }
        for (;;) {
            SkipWs();
            if (pos_ >= s_.size() || s_[pos_] != '"') {
                Fail("expected property name string");
                return std::nullopt;
            }
            auto key = ParseString();
            if (!key) return std::nullopt;
            // Keep small messages allocation-free for duplicate detection.
            // Avoid a quadratic scan for large maps and keep insertion order.
            if (!keys && obj.size() == 64) {
                keys.emplace().reserve(128);
                for (const auto& member : obj.asObject()) keys->insert(member.first);
            }
            if (keys ? !keys->insert(*key).second : obj.contains(*key)) {
                Fail("duplicate property name");
                return std::nullopt;
            }
            SkipWs();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                Fail("expected ':' after property name");
                return std::nullopt;
            }
            ++pos_;
            auto value = ParseValue(depth + 1);
            if (!value) return std::nullopt;
            obj.asObject().emplace_back(std::move(*key), std::move(*value));
            SkipWs();
            if (pos_ >= s_.size()) {
                Fail("unterminated object");
                return std::nullopt;
            }
            if (s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (s_[pos_] == '}') {
                ++pos_;
                return obj;
            }
            Fail("expected ',' or '}' in object");
            return std::nullopt;
        }
    }
};

std::optional<Json> Json::parse(std::string_view text, std::string* error) {
    if (error) error->clear();
    Parser p(text, error);
    return p.Parse();
}

void Json::dumpTo(std::string& out, int indent, int depth) const {
    auto newline = [&](int d) {
        if (indent >= 0) {
            out.push_back('\n');
            out.append(static_cast<size_t>(indent) * static_cast<size_t>(d), ' ');
        }
    };
    auto colon = [&]() {
        out.push_back(':');
        if (indent >= 0) out.push_back(' ');
    };
    switch (type_) {
        case Type::Null: out += "null"; break;
        case Type::Bool: out += b_ ? "true" : "false"; break;
        case Type::Int: out += std::to_string(i_); break;
        case Type::Double: {
            if (!std::isfinite(d_)) {
                out += "null";
            } else {
                char buf[64];
                auto r = std::to_chars(buf, buf + sizeof(buf), d_);
                if (r.ec == std::errc()) {
                    out.append(buf, r.ptr);
                } else {
                    out += std::format("{:.17g}", d_);
                }
            }
            break;
        }
        case Type::String: EscapeString(out, s_); break;
        case Type::Array: {
            if (arr_.empty()) {
                out += "[]";
                break;
            }
            out.push_back('[');
            for (size_t i = 0; i < arr_.size(); ++i) {
                if (i) out.push_back(',');
                newline(depth + 1);
                arr_[i].dumpTo(out, indent, depth + 1);
            }
            newline(depth);
            out.push_back(']');
            break;
        }
        case Type::Object: {
            if (obj_.empty()) {
                out += "{}";
                break;
            }
            out.push_back('{');
            for (size_t i = 0; i < obj_.size(); ++i) {
                if (i) out.push_back(',');
                newline(depth + 1);
                EscapeString(out, obj_[i].first, true);
                colon();
                obj_[i].second.dumpTo(out, indent, depth + 1);
            }
            newline(depth);
            out.push_back('}');
            break;
        }
    }
}

std::string Json::dump(int indent) const {
    std::string out;
    dumpTo(out, indent, 0);
    return out;
}

}  // namespace astra
