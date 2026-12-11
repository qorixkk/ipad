#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace pb::json {

enum class Type {
    Null,
    Bool,
    Int,
    Double,
    String,
    Array,
    Object
};

class Value {
public:
    using Array = std::vector<Value>;
    using Object = std::map<std::string, Value>;

    Value() = default;
    Value(std::nullptr_t) : type_(Type::Null) {}
    Value(bool b) : type_(Type::Bool), bool_val_(b) {}
    Value(int v) : type_(Type::Int), int_val_(v) {}
    Value(int64_t v) : type_(Type::Int), int_val_(v) {}
    Value(uint32_t v) : type_(Type::Int), int_val_(static_cast<int64_t>(v)) {}
    Value(double d) : type_(Type::Double), double_val_(d) {}
    Value(const char* s) : type_(Type::String), str_val_(s ? s : "") {}
    Value(std::string s) : type_(Type::String), str_val_(std::move(s)) {}
    Value(std::string_view sv) : type_(Type::String), str_val_(sv) {}
    Value(Array arr) : type_(Type::Array), arr_val_(std::move(arr)) {}
    Value(Object obj) : type_(Type::Object), obj_val_(std::move(obj)) {}

    static Value array(std::initializer_list<Value> init = {}) {
        return Value(Array(init));
    }
    static Value object(std::initializer_list<std::pair<const std::string, Value>> init = {}) {
        return Value(Object(init));
    }

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_bool() const { return type_ == Type::Bool; }
    bool is_int() const { return type_ == Type::Int; }
    bool is_number() const { return type_ == Type::Int || type_ == Type::Double; }
    bool is_string() const { return type_ == Type::String; }
    bool is_array() const { return type_ == Type::Array; }
    bool is_object() const { return type_ == Type::Object; }

    bool as_bool(bool fallback = false) const {
        return type_ == Type::Bool ? bool_val_ : fallback;
    }
    int64_t as_int(int64_t fallback = 0) const {
        if (type_ == Type::Int) return int_val_;
        if (type_ == Type::Double) return static_cast<int64_t>(double_val_);
        return fallback;
    }
    double as_double(double fallback = 0.0) const {
        if (type_ == Type::Double) return double_val_;
        if (type_ == Type::Int) return static_cast<double>(int_val_);
        return fallback;
    }
    const std::string& as_string() const {
        static const std::string empty;
        return type_ == Type::String ? str_val_ : empty;
    }
    std::string as_string(std::string_view fallback) const {
        return type_ == Type::String ? str_val_ : std::string(fallback);
    }

    const Array& as_array() const {
        static const Array empty;
        return type_ == Type::Array ? arr_val_ : empty;
    }
    Array& as_array_mut() {
        if (type_ != Type::Array) {
            type_ = Type::Array;
            arr_val_.clear();
        }
        return arr_val_;
    }

    const Object& as_object() const {
        static const Object empty;
        return type_ == Type::Object ? obj_val_ : empty;
    }
    Object& as_object_mut() {
        if (type_ != Type::Object) {
            type_ = Type::Object;
            obj_val_.clear();
        }
        return obj_val_;
    }

    void push_back(Value v) {
        as_array_mut().push_back(std::move(v));
    }

    Value& operator[](const std::string& key) {
        return as_object_mut()[key];
    }

    bool contains(const std::string& key) const {
        return type_ == Type::Object && obj_val_.find(key) != obj_val_.end();
    }

    const Value& get(const std::string& key) const {
        static const Value null_val;
        if (type_ != Type::Object) return null_val;
        auto it = obj_val_.find(key);
        return it != obj_val_.end() ? it->second : null_val;
    }

    std::string dump(bool pretty = false, int indent = 0) const;

private:
    Type type_ = Type::Null;
    bool bool_val_ = false;
    int64_t int_val_ = 0;
    double double_val_ = 0.0;
    std::string str_val_;
    Array arr_val_;
    Object obj_val_;
};

bool parse(std::string_view input, Value& out, std::string* error = nullptr);
Value parse_or_null(std::string_view input);

} // namespace pb::json
