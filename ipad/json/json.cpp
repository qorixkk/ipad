#include "json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace pb::json {

namespace {

void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

void escape_string(std::string_view s, std::string& out) {
    out.push_back('"');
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
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

class Parser {
public:
    explicit Parser(std::string_view src) : src_(src) {}

    bool parse_root(Value& out, std::string* err) {
        skip_ws();
        if (!parse_value(out, 0)) {
            if (err) *err = err_;
            return false;
        }
        skip_ws();
        if (pos_ != src_.size()) {
            err_ = "trailing characters after JSON value";
            if (err) *err = err_;
            return false;
        }
        return true;
    }

private:
    std::string_view src_;
    size_t pos_ = 0;
    std::string err_;

    void skip_ws() {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool fail(const char* msg) {
        err_ = msg;
        return false;
    }

    bool parse_value(Value& out, int depth) {
        if (depth > 64) return fail("JSON nesting too deep");
        skip_ws();
        if (pos_ >= src_.size()) return fail("unexpected end of JSON");
        char c = src_[pos_];
        if (c == 'n') return parse_null(out);
        if (c == 't' || c == 'f') return parse_bool(out);
        if (c == '"') {
            std::string s;
            if (!parse_string(s)) return false;
            out = Value(std::move(s));
            return true;
        }
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
        return fail("unexpected token in JSON");
    }

    bool parse_null(Value& out) {
        if (src_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out = Value(nullptr);
            return true;
        }
        return fail("invalid null literal");
    }

    bool parse_bool(Value& out) {
        if (src_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out = Value(true);
            return true;
        }
        if (src_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out = Value(false);
            return true;
        }
        return fail("invalid boolean literal");
    }

    bool parse_hex4(uint16_t& code) {
        if (pos_ + 4 > src_.size()) return false;
        uint16_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = src_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint16_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint16_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint16_t>(c - 'A' + 10);
            else return false;
        }
        code = v;
        return true;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return fail("expected '\"'");
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            unsigned char c = static_cast<unsigned char>(src_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return fail("unescaped control character in string");
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= src_.size()) return fail("unterminated escape sequence");
            char esc = src_[pos_++];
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
                    uint16_t u1 = 0;
                    if (!parse_hex4(u1)) return fail("invalid \\uXXXX escape");
                    uint32_t cp = u1;
                    if (u1 >= 0xD800 && u1 <= 0xDBFF) {
                        if (pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            uint16_t u2 = 0;
                            if (!parse_hex4(u2) || u2 < 0xDC00 || u2 > 0xDFFF) {
                                return fail("invalid UTF-16 surrogate pair");
                            }
                            cp = 0x10000 + (((static_cast<uint32_t>(u1) - 0xD800) << 10) |
                                            (static_cast<uint32_t>(u2) - 0xDC00));
                        } else {
                            return fail("unpaired high surrogate");
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    return fail("unknown escape character");
            }
        }
        return fail("unterminated string");
    }

    bool parse_number(Value& out) {
        size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size()) return fail("invalid number");
        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        } else {
            return fail("invalid number");
        }
        bool is_float = false;
        if (pos_ < src_.size() && src_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return fail("invalid fraction");
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return fail("invalid exponent");
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        std::string token(src_.substr(start, pos_ - start));
        if (!is_float) {
            int64_t iv = 0;
            auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), iv);
            if (ec == std::errc() && ptr == token.data() + token.size()) {
                out = Value(iv);
                return true;
            }
        }
        char* endp = nullptr;
        double dv = std::strtod(token.c_str(), &endp);
        if (!endp || endp != token.c_str() + token.size() || !std::isfinite(dv)) {
            return fail("number out of range");
        }
        out = Value(dv);
        return true;
    }

    bool parse_array(Value& out, int depth) {
        ++pos_; // '['
        Value::Array arr;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            out = Value(std::move(arr));
            return true;
        }
        while (true) {
            Value elem;
            if (!parse_value(elem, depth)) return false;
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= src_.size()) return fail("unterminated array");
            if (src_[pos_] == ']') {
                ++pos_;
                out = Value(std::move(arr));
                return true;
            }
            if (src_[pos_] != ',') return fail("expected ',' or ']' in array");
            ++pos_;
        }
    }

    bool parse_object(Value& out, int depth) {
        ++pos_; // '{'
        Value::Object obj;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            out = Value(std::move(obj));
            return true;
        }
        while (true) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') return fail("expected ':' after object key");
            ++pos_;
            Value val;
            if (!parse_value(val, depth)) return false;
            obj[std::move(key)] = std::move(val);
            skip_ws();
            if (pos_ >= src_.size()) return fail("unterminated object");
            if (src_[pos_] == '}') {
                ++pos_;
                out = Value(std::move(obj));
                return true;
            }
            if (src_[pos_] != ',') return fail("expected ',' or '}' in object");
            ++pos_;
        }
    }
};

} // namespace

std::string Value::dump(bool pretty, int indent) const {
    std::string out;
    const std::string pad(pretty ? indent * 2 : 0, ' ');
    const std::string pad_inner(pretty ? (indent + 1) * 2 : 0, ' ');
    switch (type_) {
        case Type::Null:
            return "null";
        case Type::Bool:
            return bool_val_ ? "true" : "false";
        case Type::Int:
            return std::to_string(int_val_);
        case Type::Double: {
            if (!std::isfinite(double_val_)) return "null";
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.6g", double_val_);
            return buf;
        }
        case Type::String:
            escape_string(str_val_, out);
            return out;
        case Type::Array: {
            if (arr_val_.empty()) return "[]";
            out.push_back('[');
            if (pretty) out.push_back('\n');
            for (size_t i = 0; i < arr_val_.size(); ++i) {
                if (pretty) out += pad_inner;
                out += arr_val_[i].dump(pretty, indent + 1);
                if (i + 1 < arr_val_.size()) out.push_back(',');
                if (pretty) out.push_back('\n');
            }
            if (pretty) out += pad;
            out.push_back(']');
            return out;
        }
        case Type::Object: {
            if (obj_val_.empty()) return "{}";
            out.push_back('{');
            if (pretty) out.push_back('\n');
            size_t idx = 0;
            for (const auto& [k, v] : obj_val_) {
                if (pretty) out += pad_inner;
                escape_string(k, out);
                out.push_back(':');
                if (pretty) out.push_back(' ');
                out += v.dump(pretty, indent + 1);
                if (++idx < obj_val_.size()) out.push_back(',');
                if (pretty) out.push_back('\n');
            }
            if (pretty) out += pad;
            out.push_back('}');
            return out;
        }
    }
    return "null";
}

bool parse(std::string_view input, Value& out, std::string* error) {
    Parser p(input);
    return p.parse_root(out, error);
}

Value parse_or_null(std::string_view input) {
    Value v;
    if (!parse(input, v, nullptr)) return Value(nullptr);
    return v;
}

} // namespace pb::json
