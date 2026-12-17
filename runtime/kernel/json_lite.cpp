// Strict JSON reader (json_lite.h).
#include "kernel/json_lite.h"

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace tz::json {

const Value* Value::find(const std::string& key) const {
    for (const auto& [k, v] : object)
        if (k == key) return &v;
    return nullptr;
}

const char* typeName(Value::Type type) {
    switch (type) {
        case Value::Type::Null: return "null";
        case Value::Type::Bool: return "boolean";
        case Value::Type::Number: return "number";
        case Value::Type::String: return "string";
        case Value::Type::Array: return "array";
        case Value::Type::Object: return "object";
    }
    return "?";
}

namespace {
constexpr int kMaxDepth = 64;
constexpr size_t kMaxSize = 4 * 1024 * 1024;

struct Parser {
    const std::string& s;
    size_t i = 0;
    std::string error;

    bool fail(const std::string& why) {
        if (error.empty()) {
            size_t line = 1, column = 1;
            for (size_t k = 0; k < i && k < s.size(); ++k) {
                if (s[k] == '\n') {
                    ++line;
                    column = 1;
                } else {
                    ++column;
                }
            }
            error = "line " + std::to_string(line) + ", column " + std::to_string(column) + ": " + why;
        }
        return false;
    }
    void space() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    }
    bool literal(const char* word, Value* v, Value::Type type, bool b) {
        const size_t n = std::strlen(word);
        if (s.compare(i, n, word) != 0) return fail("unexpected character");
        i += n;
        v->type = type;
        v->boolean = b;
        return true;
    }
    static void utf8(uint32_t cp, std::string& out) {
        if (cp < 0x80) {
            out += char(cp);
        } else if (cp < 0x800) {
            out += char(0xC0 | (cp >> 6));
            out += char(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += char(0xE0 | (cp >> 12));
            out += char(0x80 | ((cp >> 6) & 0x3F));
            out += char(0x80 | (cp & 0x3F));
        } else {
            out += char(0xF0 | (cp >> 18));
            out += char(0x80 | ((cp >> 12) & 0x3F));
            out += char(0x80 | ((cp >> 6) & 0x3F));
            out += char(0x80 | (cp & 0x3F));
        }
    }
    bool hex4(uint32_t* cp) {
        if (s.size() - i < 4) return fail("short \\u escape");
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') v |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= uint32_t(c - 'A' + 10);
            else return fail("bad \\u escape");
        }
        *cp = v;
        return true;
    }
    bool string(std::string* out) {
        ++i;  // opening quote
        out->clear();
        while (true) {
            if (i >= s.size()) return fail("unterminated string");
            const unsigned char c = (unsigned char)s[i];
            if (c == '"') {
                ++i;
                return true;
            }
            if (c < 0x20) return fail("control character in string");
            if (c != '\\') {
                *out += char(c);
                ++i;
                continue;
            }
            ++i;
            if (i >= s.size()) return fail("unterminated escape");
            const char e = s[i++];
            switch (e) {
                case '"': *out += '"'; break;
                case '\\': *out += '\\'; break;
                case '/': *out += '/'; break;
                case 'b': *out += '\b'; break;
                case 'f': *out += '\f'; break;
                case 'n': *out += '\n'; break;
                case 'r': *out += '\r'; break;
                case 't': *out += '\t'; break;
                case 'u': {
                    uint32_t cp;
                    if (!hex4(&cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        uint32_t low;
                        if (s.compare(i, 2, "\\u") != 0) return fail("lone surrogate");
                        i += 2;
                        if (!hex4(&low) || low < 0xDC00 || low > 0xDFFF) return fail("bad surrogate pair");
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        return fail("lone surrogate");
                    }
                    utf8(cp, *out);
                    break;
                }
                default: return fail("bad escape");
            }
        }
    }
    bool number(Value* v) {
        const size_t start = i;
        bool integer = true;
        if (s[i] == '-') ++i;
        if (i >= s.size() || !isdigit((unsigned char)s[i])) return fail("bad number");
        if (s[i] == '0') {
            ++i;
        } else {
            while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
        }
        if (i < s.size() && s[i] == '.') {
            integer = false;
            ++i;
            if (i >= s.size() || !isdigit((unsigned char)s[i])) return fail("bad number");
            while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
        }
        if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
            integer = false;
            ++i;
            if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
            if (i >= s.size() || !isdigit((unsigned char)s[i])) return fail("bad number");
            while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
        }
        v->type = Value::Type::Number;
        v->number = std::strtod(s.substr(start, i - start).c_str(), nullptr);
        v->integer = integer;
        if (!std::isfinite(v->number)) return fail("number out of range");
        return true;
    }
    bool value(Value* v, int depth) {
        if (depth > kMaxDepth) return fail("nested too deeply");
        space();
        if (i >= s.size()) return fail("unexpected end");
        const char c = s[i];
        if (c == '{') {
            v->type = Value::Type::Object;
            ++i;
            space();
            if (i < s.size() && s[i] == '}') {
                ++i;
                return true;
            }
            while (true) {
                space();
                if (i >= s.size() || s[i] != '"') return fail("expected a key string");
                std::string key;
                if (!string(&key)) return false;
                for (const auto& [k, unused] : v->object)
                    if (k == key) return fail("duplicate key \"" + key + "\"");
                space();
                if (i >= s.size() || s[i] != ':') return fail("expected ':'");
                ++i;
                Value member;
                if (!value(&member, depth + 1)) return false;
                v->object.push_back(Member{std::move(key), std::move(member)});
                space();
                if (i < s.size() && s[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < s.size() && s[i] == '}') {
                    ++i;
                    return true;
                }
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            v->type = Value::Type::Array;
            ++i;
            space();
            if (i < s.size() && s[i] == ']') {
                ++i;
                return true;
            }
            while (true) {
                Value item;
                if (!value(&item, depth + 1)) return false;
                v->array.push_back(std::move(item));
                space();
                if (i < s.size() && s[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < s.size() && s[i] == ']') {
                    ++i;
                    return true;
                }
                return fail("expected ',' or ']'");
            }
        }
        if (c == '"') {
            v->type = Value::Type::String;
            return string(&v->string);
        }
        if (c == 't') return literal("true", v, Value::Type::Bool, true);
        if (c == 'f') return literal("false", v, Value::Type::Bool, false);
        if (c == 'n') return literal("null", v, Value::Type::Null, false);
        if (c == '-' || isdigit((unsigned char)c)) return number(v);
        return fail("unexpected character");
    }
};
}  // namespace

bool parse(const std::string& text, Value* out, std::string* error) {
    if (text.size() > kMaxSize) {
        if (error) *error = "document larger than 4 MiB";
        return false;
    }
    Parser p{text};
    // A UTF-8 byte order mark is tolerated (some editors write one).
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) p.i = 3;
    Value v;
    if (!p.value(&v, 0)) {
        if (error) *error = p.error;
        return false;
    }
    p.space();
    if (p.i != text.size()) {
        p.fail("text after the document");
        if (error) *error = p.error;
        return false;
    }
    *out = std::move(v);
    return true;
}

}  // namespace tz::json
