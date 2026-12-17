// A small strict JSON reader (RFC 8259) for mod manifests (animation packs, docs/ANIMATION_PACKS.md).
// No dependencies: tools/test_anim_packs.cpp tests it on its own. Objects keep their key order;
// duplicate keys are an error (a manifest must not be ambiguous). Depth and size are bounded.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace tz::json {

struct Member;  // {key, value}: std::pair<std::string, Value> would need Value complete (libstdc++ refuses)

struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    bool integer = false;  // written without fraction or exponent
    std::string string;
    std::vector<Value> array;
    std::vector<Member> object;  // in file order

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }
    // Object member or nullptr.
    const Value* find(const std::string& key) const;
};

struct Member {
    std::string first;
    Value second;
};

// Parses a whole document. On failure returns false and sets error to "line L, column C: why".
bool parse(const std::string& text, Value* out, std::string* error);

const char* typeName(Value::Type type);

}  // namespace tz::json
