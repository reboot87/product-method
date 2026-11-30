#include "framework/serial/json.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <sstream>

namespace fw {

namespace {

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    Result<Json> parse() {
        skip_ws();
        auto value = parse_value();
        if (!value.ok()) return value.error();
        skip_ws();
        if (pos_ != text_.size()) {
            return make_error(ErrorCode::ProtocolError,
                              "JSON 尾部有多余内容，位置 " + std::to_string(pos_));
        }
        return value.value();
    }

private:
    std::string_view text_;
    std::size_t pos_{0};

    void skip_ws() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos_;
            else break;
        }
    }

    bool consume(char expected) {
        skip_ws();
        if (pos_ < text_.size() && text_[pos_] == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    Result<Json> parse_value() {
        skip_ws();
        if (pos_ >= text_.size()) {
            return make_error(ErrorCode::ProtocolError, "JSON 意外结束");
        }
        switch (text_[pos_]) {
            case 'n': return parse_keyword("null", nullptr);
            case 't': return parse_keyword("true", true);
            case 'f': return parse_keyword("false", false);
            case '"': {
                auto s = parse_string();
                return s.ok() ? Result<Json>(Json(s.value())) : Result<Json>(s.error());
            }
            case '[': return parse_array();
            case '{': return parse_object();
            default:
                if (text_[pos_] == '-' || std::isdigit(static_cast<unsigned char>(text_[pos_]))) {
                    return parse_number();
                }
                return make_error(ErrorCode::ProtocolError,
                                  "无法识别的 JSON 值，位置 " + std::to_string(pos_));
        }
    }

    template <class V>
    Result<Json> parse_keyword(std::string_view keyword, V value) {
        if (text_.substr(pos_, keyword.size()) != keyword) {
            return make_error(ErrorCode::ProtocolError, "JSON 关键字错误，位置 " +
                                                            std::to_string(pos_));
        }
        pos_ += keyword.size();
        return Json(value);
    }

    Result<std::string> parse_string() {
        if (!consume('"')) return make_error(ErrorCode::ProtocolError, "字符串缺少起始引号");
        std::string result;
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') return result;
            if (c == '\\') {
                if (pos_ >= text_.size()) break;
                const char esc = text_[pos_++];
                switch (esc) {
                    case '"':  result += '"'; break;
                    case '\\': result += '\\'; break;
                    case '/':  result += '/'; break;
                    case 'b':  result += '\b'; break;
                    case 'f':  result += '\f'; break;
                    case 'n':  result += '\n'; break;
                    case 'r':  result += '\r'; break;
                    case 't':  result += '\t'; break;
                    case 'u': {
                        auto cp = parse_hex4();
                        if (!cp.ok()) return cp.error();
                        if (cp.value() >= 0xD800 && cp.value() <= 0xDBFF && pos_ + 5 < text_.size()
                            && text_[pos_] == '\\' && text_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            auto low = parse_hex4();
                            if (low.ok() && low.value() >= 0xDC00 && low.value() <= 0xDFFF) {
                                const std::uint32_t code = 0x10000 +
                                    ((cp.value() - 0xD800) << 10) + (low.value() - 0xDC00);
                                append_utf8(result, code);
                                break;
                            }
                        }
                        append_utf8(result, cp.value());
                        break;
                    }
                    default:
                        return make_error(ErrorCode::ProtocolError,
                                          "非法转义字符 \\" + std::string(1, esc));
                }
            } else {
                result += c;
            }
        }
        return make_error(ErrorCode::ProtocolError, "字符串未闭合");
    }

    Result<std::uint32_t> parse_hex4() {
        if (pos_ + 4 > text_.size()) {
            return make_error(ErrorCode::ProtocolError, "Unicode 转义不完整");
        }
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            value <<= 4;
            if (c >= '0' && c <= '9') value += static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') value += static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') value += static_cast<std::uint32_t>(c - 'A' + 10);
            else return make_error(ErrorCode::ProtocolError, "非法十六进制字符");
        }
        return value;
    }

    static void append_utf8(std::string& out, std::uint32_t code) {
        if (code <= 0x7F) out += static_cast<char>(code);
        else if (code <= 0x7FF) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code <= 0xFFFF) {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (code >> 18));
            out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
    }

    Result<Json> parse_number() {
        const std::size_t start = pos_;
        if (text_[pos_] == '-') ++pos_;
        if (pos_ >= text_.size()) return make_error(ErrorCode::ProtocolError, "数字不完整");
        while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
        }
        const auto token = std::string(text_.substr(start, pos_ - start));
        try {
            return Json(std::stod(token));
        } catch (...) {
            return make_error(ErrorCode::ProtocolError, "非法数字: " + token);
        }
    }

    Result<Json> parse_array() {
        if (!consume('[')) return make_error(ErrorCode::ProtocolError, "数组缺少 [");
        Json::Array items;
        skip_ws();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            return Json(std::move(items));
        }
        while (true) {
            auto item = parse_value();
            if (!item.ok()) return item.error();
            items.push_back(std::move(item.value()));
            if (consume(']')) break;
            if (!consume(',')) return make_error(ErrorCode::ProtocolError, "数组缺少 , 或 ]");
        }
        return Json(std::move(items));
    }

    Result<Json> parse_object() {
        if (!consume('{')) return make_error(ErrorCode::ProtocolError, "对象缺少 {");
        Json::Object members;
        skip_ws();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            return Json(std::move(members));
        }
        while (true) {
            auto key = parse_string();
            if (!key.ok()) return key.error();
            if (!consume(':')) return make_error(ErrorCode::ProtocolError, "对象缺少 :");
            auto value = parse_value();
            if (!value.ok()) return value.error();
            members[std::move(key.value())] = std::move(value.value());
            if (consume('}')) break;
            if (!consume(',')) return make_error(ErrorCode::ProtocolError, "对象缺少 , 或 }");
        }
        return Json(std::move(members));
    }
};

void dump_string(std::string_view s, std::string& out) {
    out += '"';
    for (char raw : s) {
        const auto c = static_cast<unsigned char>(raw);
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
}

void dump_value(const Json& json, std::string& out, bool pretty, std::size_t indent) {
    switch (json.type()) {
        case Json::Type::Null:   out += "null"; break;
        case Json::Type::Bool:   out += json.as_bool() ? "true" : "false"; break;
        case Json::Type::Number: {
            const double v = json.as_double();
            if (std::floor(v) == v && std::abs(v) < 1e15) {
                out += std::to_string(static_cast<std::int64_t>(v));
            } else {
                std::ostringstream oss;
                oss << std::setprecision(15) << v;
                out += oss.str();
            }
            break;
        }
        case Json::Type::String: dump_string(json.as_string(), out); break;
        case Json::Type::Array: {
            out += '[';
            const auto& arr = json.as_array();
            for (std::size_t i = 0; i < arr.size(); ++i) {
                if (i) out += ',';
                if (pretty) out += std::string(indent + 1, ' ');
                dump_value(arr[i], out, pretty, indent + 1);
            }
            if (pretty && !arr.empty()) out += '\n' + std::string(indent, ' ');
            out += ']';
            break;
        }
        case Json::Type::Object: {
            out += '{';
            const auto& obj = json.as_object();
            std::size_t i = 0;
            for (const auto& [key, value] : obj) {
                if (i++) out += ',';
                if (pretty) out += '\n' + std::string(indent + 1, ' ');
                dump_string(key, out);
                out += ':';
                if (pretty) out += ' ';
                dump_value(value, out, pretty, indent + 1);
            }
            if (pretty && !obj.empty()) out += '\n' + std::string(indent, ' ');
            out += '}';
            break;
        }
    }
}

} // namespace

Json& Json::operator[](std::string_view key) {
    if (type() != Type::Object) data_ = Object{};
    return std::get<Object>(data_)[std::string(key)];
}

const Json& Json::at(std::string_view key) const {
    static const Json null_value{};
    if (type() != Type::Object) return null_value;
    const auto& obj = std::get<Object>(data_);
    const auto it = obj.find(std::string(key));
    return it == obj.end() ? null_value : it->second;
}

bool Json::has(std::string_view key) const {
    if (type() != Type::Object) return false;
    return std::get<Object>(data_).count(std::string(key)) != 0;
}

void Json::push_back(Json value) {
    if (type() != Type::Array) data_ = Array{};
    std::get<Array>(data_).push_back(std::move(value));
}

Result<Json> Json::parse(std::string_view text) {
    Parser parser(text);
    return parser.parse();
}

std::string Json::dump() const {
    std::string out;
    dump_value(*this, out, false, 0);
    return out;
}

std::string Json::dump_pretty(std::size_t indent) const {
    std::string out;
    dump_value(*this, out, true, indent);
    return out;
}

} // namespace fw
