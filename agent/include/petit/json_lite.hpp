#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "petit/types.hpp"

namespace petit {

// 轻量无外部依赖 JSON 值对象，用于解析 thermal_state、校准 profile、Action 参数及 OCR detail_json。
class JsonValue {
public:
    enum class Type {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object,
    };

    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue, std::less<>>;

    JsonValue() = default;
    JsonValue(std::nullptr_t) : type_(Type::Null) {}
    JsonValue(bool v) : type_(Type::Bool), bool_val_(v) {}
    JsonValue(int v) : type_(Type::Number), num_val_(static_cast<double>(v)) {}
    JsonValue(std::int64_t v) : type_(Type::Number), num_val_(static_cast<double>(v)) {}
    JsonValue(double v) : type_(Type::Number), num_val_(v) {}
    JsonValue(const char* v) : type_(Type::String), str_val_(v ? v : "") {}
    JsonValue(std::string v) : type_(Type::String), str_val_(std::move(v)) {}
    JsonValue(Array v) : type_(Type::Array), arr_val_(std::move(v)) {}
    JsonValue(Object v) : type_(Type::Object), obj_val_(std::move(v)) {}

    static JsonValue object() { return JsonValue(Object{}); }
    static JsonValue array() { return JsonValue(Array{}); }

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_bool() const { return type_ == Type::Bool; }
    bool is_number() const { return type_ == Type::Number; }
    bool is_string() const { return type_ == Type::String; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_object() const { return type_ == Type::Object; }

    bool as_bool(bool fallback = false) const { return is_bool() ? bool_val_ : fallback; }
    double as_double(double fallback = 0.0) const { return is_number() ? num_val_ : fallback; }
    int as_int(int fallback = 0) const;
    std::int64_t as_int64(std::int64_t fallback = 0) const;
    const std::string& as_string() const { return str_val_; }
    std::string as_string_or(std::string_view fallback) const {
        return is_string() ? str_val_ : std::string(fallback);
    }

    const Array& as_array() const { return arr_val_; }
    Array& as_array() { return arr_val_; }
    const Object& as_object() const { return obj_val_; }
    Object& as_object() { return obj_val_; }

    const JsonValue* find(std::string_view key) const;
    bool contains(std::string_view key) const { return find(key) != nullptr; }
    void set(std::string key, JsonValue val);
    void push_back(JsonValue val);

    std::string dump() const;

private:
    Type type_ = Type::Null;
    bool bool_val_ = false;
    double num_val_ = 0.0;
    std::string str_val_;
    Array arr_val_;
    Object obj_val_;
};

// 解析严格 JSON（限制最大嵌套深度 64 防止畸形输入栈溢出），支持 UTF-8 与 \uXXXX 代理对。
Result<JsonValue> parse_json(std::string_view text);
std::string json_escape_string(std::string_view s);

} // namespace petit
