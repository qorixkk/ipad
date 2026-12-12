#include "plist.hpp"

#include <charconv>
#include <cstdlib>

namespace pb::plist {

namespace {

std::string xml_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string xml_unescape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            auto semi = s.find(';', i + 1);
            if (semi != std::string_view::npos) {
                auto ent = s.substr(i + 1, semi - i - 1);
                if (ent == "amp") { out.push_back('&'); i = semi; continue; }
                if (ent == "lt") { out.push_back('<'); i = semi; continue; }
                if (ent == "gt") { out.push_back('>'); i = semi; continue; }
                if (ent == "quot") { out.push_back('"'); i = semi; continue; }
                if (ent == "apos") { out.push_back('\''); i = semi; continue; }
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

void dump_node(const json::Value& v, std::string& out, int indent) {
    const std::string pad(indent * 2, ' ');
    switch (v.type()) {
        case json::Type::Bool:
            out += pad + (v.as_bool() ? "<true/>\n" : "<false/>\n");
            break;
        case json::Type::Int:
            out += pad + "<integer>" + std::to_string(v.as_int()) + "</integer>\n";
            break;
        case json::Type::Double:
            out += pad + "<real>" + v.dump() + "</real>\n";
            break;
        case json::Type::String:
            out += pad + "<string>" + xml_escape(v.as_string()) + "</string>\n";
            break;
        case json::Type::Array:
            if (v.as_array().empty()) {
                out += pad + "<array/>\n";
            } else {
                out += pad + "<array>\n";
                for (const auto& elem : v.as_array()) {
                    dump_node(elem, out, indent + 1);
                }
                out += pad + "</array>\n";
            }
            break;
        case json::Type::Object:
            if (v.as_object().empty()) {
                out += pad + "<dict/>\n";
            } else {
                out += pad + "<dict>\n";
                const std::string kpad((indent + 1) * 2, ' ');
                for (const auto& [k, child] : v.as_object()) {
                    out += kpad + "<key>" + xml_escape(k) + "</key>\n";
                    dump_node(child, out, indent + 1);
                }
                out += pad + "</dict>\n";
            }
            break;
        case json::Type::Null:
            out += pad + "<string></string>\n";
            break;
    }
}

class XmlParser {
public:
    explicit XmlParser(std::string_view src) : src_(src) {}

    bool parse(json::Value& out, std::string* err) {
        while (true) {
            skip_ws_and_Prolog();
            if (pos_ >= src_.size()) {
                if (err) *err = "empty XML plist";
                return false;
            }
            std::string tag;
            bool self_closing = false;
            bool closing = false;
            if (!read_tag(tag, closing, self_closing)) {
                if (err) *err = err_;
                return false;
            }
            if (tag == "plist" && !closing && !self_closing) {
                skip_ws_and_Prolog();
                if (!parse_element(out, 0)) {
                    if (err) *err = err_;
                    return false;
                }
                return true;
            }
            return parse_element_after_tag(tag, self_closing, out, 0, err);
        }
    }

private:
    std::string_view src_;
    size_t pos_ = 0;
    std::string err_;

    bool fail(const char* m) {
        err_ = m;
        return false;
    }

    void skip_ws_and_Prolog() {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
                continue;
            }
            if (src_.substr(pos_, 4) == "<!--") {
                auto end = src_.find("-->", pos_ + 4);
                pos_ = (end == std::string_view::npos) ? src_.size() : end + 3;
                continue;
            }
            if (src_.substr(pos_, 2) == "<?") {
                auto end = src_.find("?>", pos_ + 2);
                pos_ = (end == std::string_view::npos) ? src_.size() : end + 2;
                continue;
            }
            if (src_.substr(pos_, 2) == "<!") {
                auto end = src_.find('>', pos_ + 2);
                pos_ = (end == std::string_view::npos) ? src_.size() : end + 1;
                continue;
            }
            break;
        }
    }

    bool read_tag(std::string& name, bool& closing, bool& self_closing) {
        skip_ws_and_Prolog();
        if (pos_ >= src_.size() || src_[pos_] != '<') return fail("expected '<'");
        ++pos_;
        closing = false;
        self_closing = false;
        if (pos_ < src_.size() && src_[pos_] == '/') {
            closing = true;
            ++pos_;
        }
        auto end = src_.find('>', pos_);
        if (end == std::string_view::npos) return fail("unterminated XML tag");
        std::string_view body = src_.substr(pos_, end - pos_);
        pos_ = end + 1;
        if (!body.empty() && body.back() == '/') {
            self_closing = true;
            body.remove_suffix(1);
        }
        size_t sp = 0;
        while (sp < body.size() && body[sp] != ' ' && body[sp] != '\t' && body[sp] != '\r' && body[sp] != '\n') {
            ++sp;
        }
        name.assign(body.substr(0, sp));
        return !name.empty();
    }

    bool read_text_until_close(std::string_view expected_tag, std::string& text) {
        auto close_pos = src_.find('<', pos_);
        if (close_pos == std::string_view::npos) return fail("missing closing tag");
        text = xml_unescape(src_.substr(pos_, close_pos - pos_));
        pos_ = close_pos;
        std::string tag;
        bool closing = false, self_closing = false;
        if (!read_tag(tag, closing, self_closing) || !closing || tag != expected_tag) {
            return fail("mismatched closing tag");
        }
        return true;
    }

    bool parse_element(json::Value& out, int depth) {
        if (depth > 64) return fail("plist nesting too deep");
        std::string tag;
        bool closing = false, self_closing = false;
        if (!read_tag(tag, closing, self_closing)) return false;
        if (closing) return fail("unexpected closing tag");
        return parse_element_after_tag(tag, self_closing, out, depth, nullptr);
    }

    bool parse_element_after_tag(const std::string& tag, bool self_closing, json::Value& out, int depth, std::string* err) {
        bool ok = parse_tag_body(tag, self_closing, out, depth);
        if (!ok && err) *err = err_;
        return ok;
    }

    bool parse_tag_body(const std::string& tag, bool self_closing, json::Value& out, int depth) {
        if (tag == "true") {
            if (!self_closing) {
                std::string dummy;
                if (!read_text_until_close("true", dummy)) return false;
            }
            out = json::Value(true);
            return true;
        }
        if (tag == "false") {
            if (!self_closing) {
                std::string dummy;
                if (!read_text_until_close("false", dummy)) return false;
            }
            out = json::Value(false);
            return true;
        }
        if (tag == "string" || tag == "data" || tag == "date") {
            if (self_closing) {
                out = json::Value("");
                return true;
            }
            std::string s;
            if (!read_text_until_close(tag, s)) return false;
            out = json::Value(std::move(s));
            return true;
        }
        if (tag == "integer") {
            if (self_closing) {
                out = json::Value(0);
                return true;
            }
            std::string s;
            if (!read_text_until_close("integer", s)) return false;
            int64_t v = 0;
            // Trim whitespace
            size_t a = 0, b = s.size();
            while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
            while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
            std::from_chars(s.data() + a, s.data() + b, v);
            out = json::Value(v);
            return true;
        }
        if (tag == "real") {
            if (self_closing) {
                out = json::Value(0.0);
                return true;
            }
            std::string s;
            if (!read_text_until_close("real", s)) return false;
            out = json::Value(std::strtod(s.c_str(), nullptr));
            return true;
        }
        if (tag == "array") {
            json::Value::Array arr;
            if (!self_closing) {
                while (true) {
                    skip_ws_and_Prolog();
                    std::string ctag;
                    bool closing = false, cself = false;
                    if (!read_tag(ctag, closing, cself)) return false;
                    if (closing) {
                        if (ctag != "array") return fail("mismatched </array>");
                        break;
                    }
                    json::Value elem;
                    if (!parse_tag_body(ctag, cself, elem, depth + 1)) return false;
                    arr.push_back(std::move(elem));
                }
            }
            out = json::Value(std::move(arr));
            return true;
        }
        if (tag == "dict") {
            json::Value::Object obj;
            if (!self_closing) {
                while (true) {
                    skip_ws_and_Prolog();
                    std::string ktag;
                    bool closing = false, kself = false;
                    if (!read_tag(ktag, closing, kself)) return false;
                    if (closing) {
                        if (ktag != "dict") return fail("mismatched </dict>");
                        break;
                    }
                    if (ktag != "key") return fail("expected <key> inside <dict>");
                    std::string key;
                    if (!kself && !read_text_until_close("key", key)) return false;
                    json::Value val;
                    if (!parse_element(val, depth + 1)) return false;
                    obj[std::move(key)] = std::move(val);
                }
            }
            out = json::Value(std::move(obj));
            return true;
        }
        return fail("unsupported plist tag");
    }
};

} // namespace

std::string dump_xml(const json::Value& root) {
    std::string out =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n";
    dump_node(root, out, 0);
    out += "</plist>\n";
    return out;
}

bool parse_xml(std::string_view xml, json::Value& out, std::string* error) {
    XmlParser p(xml);
    return p.parse(out, error);
}

} // namespace pb::plist
