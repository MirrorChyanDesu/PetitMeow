#include "petit/json_lite.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sstream>

namespace petit {

namespace {

constexpr int kMaxJsonDepth = 64;

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class Parser {
public:
    explicit Parser(std::string_view input) : input_(input) {}

    Result<JsonValue> parse() {
        skip_ws();
        auto val = parse_value(0);
        if (!val.ok()) {
            return val;
        }
        skip_ws();
        if (pos_ != input_.size()) {
            return error("JSON 末尾存在多余字符");
        }
        return val;
    }

private:
    Result<JsonValue> error(const std::string& msg) const {
        return Result<JsonValue>::failure(msg + " (offset=" + std::to_string(pos_) + ")");
    }

    void skip_ws() {
        while (pos_ < input_.size()) {
            const char ch = input_[pos_];
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool consume(char expected) {
        if (pos_ < input_.size() && input_[pos_] == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    Result<JsonValue> parse_value(int depth) {
        if (depth > kMaxJsonDepth) {
            return error("JSON 嵌套深度超过安全上限");
        }
        skip_ws();
        if (pos_ >= input_.size()) {
            return error("意外到达 JSON 结尾");
        }
        const char ch = input_[pos_];
        if (ch == '{') {
            return parse_object(depth + 1);
        }
        if (ch == '[') {
            return parse_array(depth + 1);
        }
        if (ch == '"') {
            auto s = parse_string();
            if (!s.ok()) {
                return Result<JsonValue>::failure(s.error);
            }
            return Result<JsonValue>::success(JsonValue(std::move(s.value)));
        }
        if (ch == 't') {
            if (input_.substr(pos_, 4) == "true") {
                pos_ += 4;
                return Result<JsonValue>::success(JsonValue(true));
            }
            return error("非法字面量");
        }
        if (ch == 'f') {
            if (input_.substr(pos_, 5) == "false") {
                pos_ += 5;
                return Result<JsonValue>::success(JsonValue(false));
            }
            return error("非法字面量");
        }
        if (ch == 'n') {
            if (input_.substr(pos_, 4) == "null") {
                pos_ += 4;
                return Result<JsonValue>::success(JsonValue(nullptr));
            }
            return error("非法字面量");
        }
        if (ch == '-' || (ch >= '0' && ch <= '9')) {
            return parse_number();
        }
        return error("非法 JSON 起始字符");
    }

    Result<JsonValue> parse_object(int depth) {
        ++pos_; // '{'
        JsonValue::Object obj;
        skip_ws();
        if (consume('}')) {
            return Result<JsonValue>::success(JsonValue(std::move(obj)));
        }
        while (true) {
            skip_ws();
            if (pos_ >= input_.size() || input_[pos_] != '"') {
                return error("对象键必须为字符串");
            }
            auto key = parse_string();
            if (!key.ok()) {
                return Result<JsonValue>::failure(key.error);
            }
            skip_ws();
            if (!consume(':')) {
                return error("对象键值之间缺少 ':'");
            }
            auto val = parse_value(depth);
            if (!val.ok()) {
                return val;
            }
            obj.insert_or_assign(std::move(key.value), std::move(val.value));
            skip_ws();
            if (consume('}')) {
                return Result<JsonValue>::success(JsonValue(std::move(obj)));
            }
            if (!consume(',')) {
                return error("对象成员之间缺少 ',' 或 '}'");
            }
        }
    }

    Result<JsonValue> parse_array(int depth) {
        ++pos_; // '['
        JsonValue::Array arr;
        skip_ws();
        if (consume(']')) {
            return Result<JsonValue>::success(JsonValue(std::move(arr)));
        }
        while (true) {
            auto val = parse_value(depth);
            if (!val.ok()) {
                return val;
            }
            arr.push_back(std::move(val.value));
            skip_ws();
            if (consume(']')) {
                return Result<JsonValue>::success(JsonValue(std::move(arr)));
            }
            if (!consume(',')) {
                return error("数组元素之间缺少 ',' 或 ']'");
            }
        }
    }

    bool parse_hex4(std::uint32_t& out) {
        if (pos_ + 4 > input_.size()) {
            return false;
        }
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = input_[pos_++];
            out <<= 4;
            if (ch >= '0' && ch <= '9') {
                out |= static_cast<std::uint32_t>(ch - '0');
            } else if (ch >= 'a' && ch <= 'f') {
                out |= static_cast<std::uint32_t>(ch - 'a' + 10);
            } else if (ch >= 'A' && ch <= 'F') {
                out |= static_cast<std::uint32_t>(ch - 'A' + 10);
            } else {
                return false;
            }
        }
        return true;
    }

    Result<std::string> parse_string() {
        ++pos_; // '"'
        std::string out;
        while (pos_ < input_.size()) {
            const unsigned char uch = static_cast<unsigned char>(input_[pos_++]);
            if (uch == '"') {
                return Result<std::string>::success(std::move(out));
            }
            if (uch < 0x20u) {
                return Result<std::string>::failure("字符串包含未转义控制字符");
            }
            if (uch != '\\') {
                out.push_back(static_cast<char>(uch));
                continue;
            }
            if (pos_ >= input_.size()) {
                return Result<std::string>::failure("字符串转义序列截断");
            }
            const char esc = input_[pos_++];
            switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                std::uint32_t cp = 0;
                if (!parse_hex4(cp)) {
                    return Result<std::string>::failure("非法 \\uXXXX 转义");
                }
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    if (pos_ + 2 > input_.size() || input_[pos_] != '\\' || input_[pos_ + 1] != 'u') {
                        return Result<std::string>::failure("UTF-16 高代理缺少低代理");
                    }
                    pos_ += 2;
                    std::uint32_t low = 0;
                    if (!parse_hex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                        return Result<std::string>::failure("UTF-16 低代理非法");
                    }
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    return Result<std::string>::failure("孤立 UTF-16 低代理");
                }
                append_utf8(out, cp);
                break;
            }
            default:
                return Result<std::string>::failure("未知字符串转义字符");
            }
        }
        return Result<std::string>::failure("字符串缺少结束引号");
    }

    Result<JsonValue> parse_number() {
        const std::size_t start = pos_;
        if (input_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= input_.size()) {
            return error("数字格式不完整");
        }
        if (input_[pos_] == '0') {
            ++pos_;
            if (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                return error("数字不允许前导零");
            }
        } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return error("数字整数部分非法");
        }

        if (pos_ < input_.size() && input_[pos_] == '.') {
            ++pos_;
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
                return error("数字小数部分非法");
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        }
        if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= input_.size() || input_[pos_] < '0' || input_[pos_] > '9') {
                return error("数字指数部分非法");
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9') {
                ++pos_;
            }
        }

        const std::string token(input_.substr(start, pos_ - start));
        char* end_ptr = nullptr;
        const double val = std::strtod(token.c_str(), &end_ptr);
        if (end_ptr != token.c_str() + token.size() || !std::isfinite(val)) {
            return error("数字超出 double 有限范围");
        }
        return Result<JsonValue>::success(JsonValue(val));
    }

    std::string_view input_;
    std::size_t pos_ = 0;
};

} // namespace

int JsonValue::as_int(int fallback) const {
    if (!is_number() || !std::isfinite(num_val_)) {
        return fallback;
    }
    if (num_val_ < static_cast<double>(std::numeric_limits<int>::min()) ||
        num_val_ > static_cast<double>(std::numeric_limits<int>::max())) {
        return fallback;
    }
    return static_cast<int>(std::llround(num_val_));
}

std::int64_t JsonValue::as_int64(std::int64_t fallback) const {
    if (!is_number() || !std::isfinite(num_val_)) {
        return fallback;
    }
    return static_cast<std::int64_t>(std::llround(num_val_));
}

const JsonValue* JsonValue::find(std::string_view key) const {
    if (!is_object()) {
        return nullptr;
    }
    const auto it = obj_val_.find(key);
    return (it == obj_val_.end()) ? nullptr : &it->second;
}

void JsonValue::set(std::string key, JsonValue val) {
    if (type_ != Type::Object) {
        type_ = Type::Object;
        obj_val_.clear();
    }
    obj_val_.insert_or_assign(std::move(key), std::move(val));
}

void JsonValue::push_back(JsonValue val) {
    if (type_ != Type::Array) {
        type_ = Type::Array;
        arr_val_.clear();
    }
    arr_val_.push_back(std::move(val));
}

std::string json_escape_string(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char ch : s) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20u) {
                char buf[7];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                out += buf;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

std::string JsonValue::dump() const {
    switch (type_) {
    case Type::Null:
        return "null";
    case Type::Bool:
        return bool_val_ ? "true" : "false";
    case Type::Number: {
        if (!std::isfinite(num_val_)) {
            return "null";
        }
        const double rounded = std::round(num_val_);
        if (std::abs(num_val_ - rounded) < 1e-12 &&
            std::abs(rounded) < 9007199254740992.0) {
            return std::to_string(static_cast<std::int64_t>(rounded));
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.15g", num_val_);
        return std::string(buf);
    }
    case Type::String:
        return json_escape_string(str_val_);
    case Type::Array: {
        std::string out = "[";
        for (std::size_t i = 0; i < arr_val_.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            out += arr_val_[i].dump();
        }
        out.push_back(']');
        return out;
    }
    case Type::Object: {
        std::string out = "{";
        bool first = true;
        for (const auto& [k, v] : obj_val_) {
            if (!first) {
                out.push_back(',');
            }
            first = false;
            out += json_escape_string(k);
            out.push_back(':');
            out += v.dump();
        }
        out.push_back('}');
        return out;
    }
    }
    return "null";
}

Result<JsonValue> parse_json(std::string_view text) {
    // 兼容意外带 UTF-8 BOM 的外部配置文件，防止解析首字节失败。
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEFu &&
        static_cast<unsigned char>(text[1]) == 0xBBu &&
        static_cast<unsigned char>(text[2]) == 0xBFu) {
        text.remove_prefix(3);
    }
    Parser parser(text);
    return parser.parse();
}

} // namespace petit
