#pragma once

#include "core/common.h"

#include <cmath>
#include <type_traits>

namespace astra {

/// Minimal strict JSON value with UTF-8 strings, unique object keys and stable insertion order.
class Json {
public:
    enum class Type { Null, Bool, Int, Double, String, Array, Object };
    using Array = std::vector<Json>;
    using Member = std::pair<std::string, Json>;
    using Object = std::vector<Member>;

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool b) : type_(Type::Bool), b_(b) {}
    template <class T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<std::decay_t<T>, bool>, int> = 0>
    Json(T v) : type_(Type::Int), i_(static_cast<int64_t>(v)) {}
    Json(double d) : type_(Type::Double), d_(d) {}
    Json(const char* s) : type_(Type::String), s_(SanitizeUtf8(s ? s : "")) {}
    Json(const std::string& s) : type_(Type::String), s_(SanitizeUtf8(s)) {}
    Json(std::string&& s) : type_(Type::String), s_(IsAscii(s) ? std::move(s) : SanitizeUtf8(s)) {}
    Json(std::string_view s) : type_(Type::String), s_(SanitizeUtf8(s)) {}
    Json(std::initializer_list<Member> members) : type_(Type::Object), obj_(members) {}

    static Json array() {
        Json j;
        j.type_ = Type::Array;
        return j;
    }
    static Json array(std::initializer_list<Json> items) {
        Json j = array();
        j.arr_.assign(items.begin(), items.end());
        return j;
    }
    static Json object() {
        Json j;
        j.type_ = Type::Object;
        return j;
    }

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isInt() const { return type_ == Type::Int; }
    bool isDouble() const { return type_ == Type::Double; }
    bool isNumber() const { return type_ == Type::Int || type_ == Type::Double; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    bool asBool(bool def = false) const {
        switch (type_) {
            case Type::Bool: return b_;
            case Type::Int: return i_ != 0;
            case Type::Double: return d_ != 0.0;
            default: return def;
        }
    }
    int64_t asInt(int64_t def = 0) const {
        switch (type_) {
            case Type::Int: return i_;
            // INT64_MAX rounds up to 2^63 as a double. Keep the upper bound exclusive.
            case Type::Double: return d_ >= -0x1p63 && d_ < 0x1p63 ? static_cast<int64_t>(d_) : def;
            case Type::Bool: return b_ ? 1 : 0;
            default: return def;
        }
    }
    double asDouble(double def = 0.0) const {
        switch (type_) {
            case Type::Double: return d_;
            case Type::Int: return static_cast<double>(i_);
            case Type::Bool: return b_ ? 1.0 : 0.0;
            default: return def;
        }
    }
    const std::string& asString() const {
        static const std::string kEmpty;
        return type_ == Type::String ? s_ : kEmpty;
    }
    const Array& asArray() const {
        static const Array kEmpty;
        return type_ == Type::Array ? arr_ : kEmpty;
    }
    Array& asArray() {
        if (type_ != Type::Array) {
            type_ = Type::Array;
            arr_.clear();
        }
        return arr_;
    }
    const Object& asObject() const {
        static const Object kEmpty;
        return type_ == Type::Object ? obj_ : kEmpty;
    }
    Object& asObject() {
        if (type_ != Type::Object) {
            type_ = Type::Object;
            obj_.clear();
        }
        return obj_;
    }

    const Json* find(std::string_view key) const {
        if (type_ != Type::Object) return nullptr;
        for (const auto& [k, v] : obj_) {
            if (k == key) return &v;
        }
        return nullptr;
    }
    Json* find(std::string_view key) {
        if (type_ != Type::Object) return nullptr;
        for (auto& [k, v] : obj_) {
            if (k == key) return &v;
        }
        return nullptr;
    }
    bool contains(std::string_view key) const { return find(key) != nullptr; }

    Json& operator[](std::string_view key) {
        if (type_ != Type::Object) {
            type_ = Type::Object;
            obj_.clear();
        }
        for (auto& [k, v] : obj_) {
            if (k == key) return v;
        }
        obj_.emplace_back(std::string(key), Json());
        return obj_.back().second;
    }
    Json& set(std::string_view key, Json value) {
        (*this)[key] = std::move(value);
        return *this;
    }
    Json& push(Json value) {
        asArray().push_back(std::move(value));
        return *this;
    }
    void erase(std::string_view key) {
        if (type_ != Type::Object) return;
        for (auto it = obj_.begin(); it != obj_.end(); ++it) {
            if (it->first == key) {
                obj_.erase(it);
                return;
            }
        }
    }
    size_t size() const {
        if (type_ == Type::Array) return arr_.size();
        if (type_ == Type::Object) return obj_.size();
        return 0;
    }
    bool empty() const { return size() == 0; }

    std::string str(std::string_view key, const std::string& def = {}) const {
        const Json* v = find(key);
        return v && v->isString() ? v->s_ : def;
    }
    int64_t intVal(std::string_view key, int64_t def = 0) const {
        const Json* v = find(key);
        return v ? v->asInt(def) : def;
    }
    bool boolVal(std::string_view key, bool def = false) const {
        const Json* v = find(key);
        return v ? v->asBool(def) : def;
    }
    double doubleVal(std::string_view key, double def = 0.0) const {
        const Json* v = find(key);
        return v ? v->asDouble(def) : def;
    }
    const Json* arrayAt(std::string_view key) const {
        const Json* v = find(key);
        return v && v->isArray() ? v : nullptr;
    }

    bool operator==(const Json& o) const {
        if (type_ != o.type_) return false;
        switch (type_) {
            case Type::Null: return true;
            case Type::Bool: return b_ == o.b_;
            case Type::Int: return i_ == o.i_;
            case Type::Double: return d_ == o.d_;
            case Type::String: return s_ == o.s_;
            case Type::Array: return arr_ == o.arr_;
            case Type::Object: return obj_ == o.obj_;
        }
        return false;
    }
    bool operator!=(const Json& o) const { return !(*this == o); }

    std::string dump(int indent = -1) const;
    static std::optional<Json> parse(std::string_view text, std::string* error = nullptr);

private:
    class Parser;
    void dumpTo(std::string& out, int indent, int depth) const;

    Type type_ = Type::Null;
    bool b_ = false;
    int64_t i_ = 0;
    double d_ = 0.0;
    std::string s_;
    Array arr_;
    Object obj_;
};

}  // namespace astra
