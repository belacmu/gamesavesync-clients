// Minimal JSON value, parser and writer. No exceptions, no dependencies.
#pragma once
#include <map>
#include <string>
#include <vector>

namespace gss
{
    class Json
    {
        public:
            enum class Type { Null, Bool, Number, String, Array, Object };
            using Array  = std::vector<Json>;
            using Object = std::map<std::string, Json>;

            Json() = default;
            Json(bool value) : m_type(Type::Bool), m_bool(value) {}
            Json(int value) : m_type(Type::Number), m_number(value) {}
            Json(long long value) : m_type(Type::Number), m_number(static_cast<double>(value)) {}
            Json(double value) : m_type(Type::Number), m_number(value) {}
            Json(const char *value) : m_type(Type::String), m_string(value) {}
            Json(std::string value) : m_type(Type::String), m_string(std::move(value)) {}

            static Json array() { Json j; j.m_type = Type::Array; return j; }
            static Json object() { Json j; j.m_type = Type::Object; return j; }

            Type type() const { return m_type; }
            bool is_null() const { return m_type == Type::Null; }
            bool is_object() const { return m_type == Type::Object; }
            bool is_array() const { return m_type == Type::Array; }
            bool is_string() const { return m_type == Type::String; }
            bool is_number() const { return m_type == Type::Number; }

            // Lenient getters: a wrong type gives the fallback, never a crash.
            const std::string &str(const std::string &fallback = empty_string()) const { return is_string() ? m_string : fallback; }
            double num(double fallback = 0) const { return is_number() ? m_number : fallback; }
            bool boolean(bool fallback = false) const { return m_type == Type::Bool ? m_bool : fallback; }
            const Array &items() const { return m_type == Type::Array ? m_array : empty_array(); }
            const Object &members() const { return m_type == Type::Object ? m_object : empty_object(); }

            // Object access. get() returns a null value when the key is missing. set() and push() return *this, so calls chain.
            const Json &get(const std::string &key) const;
            bool has(const std::string &key) const { return m_type == Type::Object && m_object.count(key) > 0; }
            Json &set(const std::string &key, Json value);
            Json &push(Json value);

            // In-place edits (for changing one part of a document and leaving the rest exactly as it was). member() creates the key (as null) when it is
            // missing, and makes this value an object if it is not one; elements() makes it an array if it is not one.
            Json &member(const std::string &key);
            Array &elements();
            Object &object_members();
            void remove(const std::string &key);

            std::string dump(bool pretty = false) const;
            static bool parse(const std::string &text, Json &out, std::string *error = nullptr);

        private:
            static const std::string &empty_string();
            static const Array &empty_array();
            static const Object &empty_object();
            void write(std::string &out, bool pretty, int depth) const;

            Type m_type{Type::Null};
            bool m_bool{};
            double m_number{};
            std::string m_string{};
            Array m_array{};
            Object m_object{};
    };
} // namespace gss
