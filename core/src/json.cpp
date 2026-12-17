#include "gss/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gss
{
    const std::string &Json::empty_string() { static const std::string v; return v; }
    const Json::Array &Json::empty_array() { static const Array v; return v; }
    const Json::Object &Json::empty_object() { static const Object v; return v; }

    const Json &Json::get(const std::string &key) const
    {
        static const Json null_value;
        if (m_type != Type::Object) { return null_value; }
        auto found = m_object.find(key);
        return found == m_object.end() ? null_value : found->second;
    }

    Json &Json::set(const std::string &key, Json value)
    {
        if (m_type != Type::Object) { *this = Json::object(); }
        m_object[key] = std::move(value);
        return *this;
    }

    Json &Json::push(Json value)
    {
        if (m_type != Type::Array) { *this = Json::array(); }
        m_array.push_back(std::move(value));
        return *this;
    }

    // ---- writer ---------------------------------------------------------------------------------------------

    static void write_string(std::string &out, const std::string &text)
    {
        out.push_back('"');
        for (unsigned char c : text)
        {
            switch (c)
            {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20)
                    {
                        char buffer[8];
                        std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                        out += buffer;
                    }
                    else { out.push_back(static_cast<char>(c)); }
            }
        }
        out.push_back('"');
    }

    static void write_indent(std::string &out, bool pretty, int depth)
    {
        if (!pretty) { return; }
        out.push_back('\n');
        out.append(static_cast<size_t>(depth) * 2, ' ');
    }

    void Json::write(std::string &out, bool pretty, int depth) const
    {
        switch (m_type)
        {
            case Type::Null: out += "null"; break;
            case Type::Bool: out += m_bool ? "true" : "false"; break;
            case Type::Number:
            {
                char buffer[40];
                if (std::floor(m_number) == m_number && std::fabs(m_number) < 9e15) { std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(m_number)); }
                else { std::snprintf(buffer, sizeof(buffer), "%.9g", m_number); }
                out += buffer;
                break;
            }
            case Type::String: write_string(out, m_string); break;
            case Type::Array:
            {
                out.push_back('[');
                bool first = true;
                for (const Json &item : m_array)
                {
                    if (!first) { out.push_back(','); }
                    first = false;
                    write_indent(out, pretty, depth + 1);
                    item.write(out, pretty, depth + 1);
                }
                if (!m_array.empty()) { write_indent(out, pretty, depth); }
                out.push_back(']');
                break;
            }
            case Type::Object:
            {
                out.push_back('{');
                bool first = true;
                for (const auto &[key, value] : m_object)
                {
                    if (!first) { out.push_back(','); }
                    first = false;
                    write_indent(out, pretty, depth + 1);
                    write_string(out, key);
                    out += pretty ? ": " : ":";
                    value.write(out, pretty, depth + 1);
                }
                if (!m_object.empty()) { write_indent(out, pretty, depth); }
                out.push_back('}');
                break;
            }
        }
    }

    Json &Json::member(const std::string &key)
    {
        if (m_type != Type::Object) { *this = Json::object(); }
        return m_object[key];
    }

    Json::Array &Json::elements()
    {
        if (m_type != Type::Array) { *this = Json::array(); }
        return m_array;
    }

    Json::Object &Json::object_members()
    {
        if (m_type != Type::Object) { *this = Json::object(); }
        return m_object;
    }

    void Json::remove(const std::string &key)
    {
        if (m_type == Type::Object) { m_object.erase(key); }
    }

    std::string Json::dump(bool pretty) const
    {
        std::string out;
        write(out, pretty, 0);
        return out;
    }

    // ---- parser ---------------------------------------------------------------------------------------------

    namespace
    {
        struct Parser
        {
            const std::string &text;
            size_t pos{};
            std::string error{};
            int depth{};

            bool fail(const char *message)
            {
                if (error.empty()) { error = std::string(message) + " at offset " + std::to_string(pos); }
                return false;
            }
            void skip() { while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\n' || text[pos] == '\r' || text[pos] == '\t')) { ++pos; } }
            bool literal(const char *word)
            {
                size_t length = 0;
                while (word[length]) { ++length; }
                if (text.compare(pos, length, word) != 0) { return false; }
                pos += length;
                return true;
            }
            static void utf8(std::string &out, unsigned code)
            {
                if (code < 0x80) { out.push_back(static_cast<char>(code)); }
                else if (code < 0x800) { out.push_back(static_cast<char>(0xC0 | (code >> 6))); out.push_back(static_cast<char>(0x80 | (code & 0x3F))); }
                else if (code < 0x10000) { out.push_back(static_cast<char>(0xE0 | (code >> 12))); out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (code & 0x3F))); }
                else { out.push_back(static_cast<char>(0xF0 | (code >> 18))); out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F))); out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (code & 0x3F))); }
            }
            bool hex4(unsigned &value)
            {
                if (pos + 4 > text.size()) { return fail("short \\u escape"); }
                value = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const char c = text[pos++];
                    value <<= 4;
                    if (c >= '0' && c <= '9') { value |= static_cast<unsigned>(c - '0'); }
                    else if (c >= 'a' && c <= 'f') { value |= static_cast<unsigned>(c - 'a' + 10); }
                    else if (c >= 'A' && c <= 'F') { value |= static_cast<unsigned>(c - 'A' + 10); }
                    else { return fail("bad \\u escape"); }
                }
                return true;
            }
            bool string(std::string &out)
            {
                ++pos; // opening quote
                while (pos < text.size())
                {
                    const char c = text[pos++];
                    if (c == '"') { return true; }
                    if (c != '\\') { out.push_back(c); continue; }
                    if (pos >= text.size()) { return fail("dangling escape"); }
                    const char e = text[pos++];
                    switch (e)
                    {
                        case '"': out.push_back('"'); break;
                        case '\\': out.push_back('\\'); break;
                        case '/': out.push_back('/'); break;
                        case 'b': out.push_back('\b'); break;
                        case 'f': out.push_back('\f'); break;
                        case 'n': out.push_back('\n'); break;
                        case 'r': out.push_back('\r'); break;
                        case 't': out.push_back('\t'); break;
                        case 'u':
                        {
                            unsigned code = 0;
                            if (!hex4(code)) { return false; }
                            if (code >= 0xD800 && code < 0xDC00 && text.compare(pos, 2, "\\u") == 0)
                            {
                                pos += 2;
                                unsigned low = 0;
                                if (!hex4(low)) { return false; }
                                code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                            }
                            utf8(out, code);
                            break;
                        }
                        default: return fail("bad escape");
                    }
                }
                return fail("unterminated string");
            }
            bool value(Json &out)
            {
                if (++depth > 64) { return fail("nesting too deep"); }
                struct Guard { int &d; ~Guard() { --d; } } guard{depth};
                skip();
                if (pos >= text.size()) { return fail("unexpected end"); }
                const char c = text[pos];
                if (c == '{')
                {
                    ++pos;
                    out = Json::object();
                    skip();
                    if (pos < text.size() && text[pos] == '}') { ++pos; return true; }
                    while (true)
                    {
                        skip();
                        if (pos >= text.size() || text[pos] != '"') { return fail("expected key"); }
                        std::string key;
                        if (!string(key)) { return false; }
                        skip();
                        if (pos >= text.size() || text[pos] != ':') { return fail("expected ':'"); }
                        ++pos;
                        Json item;
                        if (!value(item)) { return false; }
                        out.set(key, std::move(item));
                        skip();
                        if (pos < text.size() && text[pos] == ',') { ++pos; continue; }
                        if (pos < text.size() && text[pos] == '}') { ++pos; return true; }
                        return fail("expected ',' or '}'");
                    }
                }
                if (c == '[')
                {
                    ++pos;
                    out = Json::array();
                    skip();
                    if (pos < text.size() && text[pos] == ']') { ++pos; return true; }
                    while (true)
                    {
                        Json item;
                        if (!value(item)) { return false; }
                        out.push(std::move(item));
                        skip();
                        if (pos < text.size() && text[pos] == ',') { ++pos; continue; }
                        if (pos < text.size() && text[pos] == ']') { ++pos; return true; }
                        return fail("expected ',' or ']'");
                    }
                }
                if (c == '"')
                {
                    std::string s;
                    if (!string(s)) { return false; }
                    out = Json(std::move(s));
                    return true;
                }
                if (literal("true")) { out = Json(true); return true; }
                if (literal("false")) { out = Json(false); return true; }
                if (literal("null")) { out = Json(); return true; }
                if (c == '-' || (c >= '0' && c <= '9'))
                {
                    const char *begin = text.c_str() + pos;
                    char *end = nullptr;
                    const double number = std::strtod(begin, &end);
                    if (end == begin) { return fail("bad number"); }
                    pos += static_cast<size_t>(end - begin);
                    out = Json(number);
                    return true;
                }
                return fail("unexpected character");
            }
        };
    } // namespace

    bool Json::parse(const std::string &text, Json &out, std::string *error)
    {
        Parser parser{text};
        Json result;
        if (!parser.value(result))
        {
            if (error) { *error = parser.error; }
            return false;
        }
        parser.skip();
        if (parser.pos != text.size())
        {
            if (error) { *error = "trailing text after JSON"; }
            return false;
        }
        out = std::move(result);
        return true;
    }
} // namespace gss
