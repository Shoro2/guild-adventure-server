/*
 * JsonUtil.h — lightweight self-contained JSON serializer and parser for mod-guild-adventure
 * telemetry (BotTelemetry) and local debug HTTP RPC (DebugHttpServer). Zero external dependencies.
 */

#ifndef MOD_GUILD_ADVENTURE_JSON_UTIL_H
#define MOD_GUILD_ADVENTURE_JSON_UTIL_H

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace GuildAdventure
{

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue, std::less<>>;

struct JsonValue
{
    using Storage = std::variant<std::nullptr_t, bool, int64_t, double, std::string, JsonArray, JsonObject>;
    Storage value{ nullptr };

    JsonValue() = default;
    JsonValue(std::nullptr_t) : value(nullptr) { }
    JsonValue(bool b) : value(b) { }
    JsonValue(int64_t i) : value(i) { }
    JsonValue(double d) : value(d) { }
    JsonValue(std::string s) : value(std::move(s)) { }
    JsonValue(JsonArray a) : value(std::move(a)) { }
    JsonValue(JsonObject o) : value(std::move(o)) { }

    bool IsNull() const { return std::holds_alternative<std::nullptr_t>(value); }
    bool IsBool() const { return std::holds_alternative<bool>(value); }
    bool IsInt() const { return std::holds_alternative<int64_t>(value); }
    bool IsDouble() const { return std::holds_alternative<double>(value); }
    bool IsNumber() const { return IsInt() || IsDouble(); }
    bool IsString() const { return std::holds_alternative<std::string>(value); }
    bool IsArray() const { return std::holds_alternative<JsonArray>(value); }
    bool IsObject() const { return std::holds_alternative<JsonObject>(value); }

    bool AsBool(bool def = false) const
    {
        if (auto const* p = std::get_if<bool>(&value))
            return *p;
        return def;
    }

    int64_t AsInt(int64_t def = 0) const
    {
        if (auto const* p = std::get_if<int64_t>(&value))
            return *p;
        if (auto const* d = std::get_if<double>(&value))
            return static_cast<int64_t>(*d);
        return def;
    }

    uint32_t AsUInt32(uint32_t def = 0) const
    {
        int64_t const v = AsInt(static_cast<int64_t>(def));
        return v < 0 ? def : static_cast<uint32_t>(v);
    }

    double AsDouble(double def = 0.0) const
    {
        if (auto const* d = std::get_if<double>(&value))
            return *d;
        if (auto const* i = std::get_if<int64_t>(&value))
            return static_cast<double>(*i);
        return def;
    }

    std::string AsString(std::string_view def = {}) const
    {
        if (auto const* s = std::get_if<std::string>(&value))
            return *s;
        return std::string(def);
    }

    JsonArray const* AsArray() const { return std::get_if<JsonArray>(&value); }
    JsonObject const* AsObject() const { return std::get_if<JsonObject>(&value); }

    JsonValue const* Get(std::string_view key) const
    {
        auto const* obj = AsObject();
        if (!obj)
            return nullptr;
        auto it = obj->find(key);
        return it != obj->end() ? &it->second : nullptr;
    }
};

inline void AppendJsonEscapedString(std::string& out, std::string_view s)
{
    out.push_back('"');
    for (unsigned char c : s)
    {
        switch (c)
        {
            case '"':  out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20)
                {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out.append(buf);
                }
                else
                    out.push_back(static_cast<char>(c));
                break;
        }
    }
    out.push_back('"');
}

inline std::string FormatJsonDouble(double v)
{
    if (!std::isfinite(v))
        return "0";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.4f", v);
    std::string s(buf);
    if (s.find('.') != std::string::npos)
    {
        while (!s.empty() && s.back() == '0')
            s.pop_back();
        if (!s.empty() && s.back() == '.')
            s.push_back('0');
    }
    if (s == "-0.0" || s == "-0")
        return "0.0";
    return s;
}

class JsonWriter
{
public:
    explicit JsonWriter(std::size_t reserveBytes = 1024)
    {
        _buf.reserve(reserveBytes);
    }

    void BeginObject()
    {
        CommaIfNeeded();
        _buf.push_back('{');
        _stack.push_back({ true, true });
    }

    void EndObject()
    {
        _buf.push_back('}');
        if (!_stack.empty())
            _stack.pop_back();
    }

    void BeginArray()
    {
        CommaIfNeeded();
        _buf.push_back('[');
        _stack.push_back({ false, true });
    }

    void EndArray()
    {
        _buf.push_back(']');
        if (!_stack.empty())
            _stack.pop_back();
    }

    void Key(std::string_view k)
    {
        CommaIfNeeded();
        AppendJsonEscapedString(_buf, k);
        _buf.push_back(':');
        _afterKey = true;
    }

    void Null() { CommaIfNeeded(); _buf.append("null"); }
    void Bool(bool v) { CommaIfNeeded(); _buf.append(v ? "true" : "false"); }
    void Int(int64_t v) { CommaIfNeeded(); _buf.append(std::to_string(v)); }
    void UInt(uint64_t v) { CommaIfNeeded(); _buf.append(std::to_string(v)); }
    void Double(double v) { CommaIfNeeded(); _buf.append(FormatJsonDouble(v)); }
    void String(std::string_view s) { CommaIfNeeded(); AppendJsonEscapedString(_buf, s); }
    void RawJson(std::string_view raw) { CommaIfNeeded(); _buf.append(raw); }

    void FieldNull(std::string_view k) { Key(k); Null(); }
    void FieldBool(std::string_view k, bool v) { Key(k); Bool(v); }
    void FieldInt(std::string_view k, int64_t v) { Key(k); Int(v); }
    void FieldUInt(std::string_view k, uint64_t v) { Key(k); UInt(v); }
    void FieldDouble(std::string_view k, double v) { Key(k); Double(v); }
    void FieldString(std::string_view k, std::string_view v) { Key(k); String(v); }
    void FieldRaw(std::string_view k, std::string_view raw) { Key(k); RawJson(raw); }

    std::string Take() { return std::move(_buf); }
    std::string const& Str() const { return _buf; }

private:
    struct Frame
    {
        bool isObject;
        bool first;
    };

    void CommaIfNeeded()
    {
        if (_afterKey)
        {
            _afterKey = false;
            return;
        }
        if (!_stack.empty())
        {
            if (!_stack.back().first)
                _buf.push_back(',');
            _stack.back().first = false;
        }
    }

    std::string _buf;
    std::vector<Frame> _stack;
    bool _afterKey{ false };
};

class JsonParser
{
public:
    explicit JsonParser(std::string_view input) : _in(input) { }

    std::optional<JsonValue> Parse()
    {
        SkipWs();
        auto val = ParseValue(0);
        if (!val)
            return std::nullopt;
        SkipWs();
        if (_pos != _in.size())
            return std::nullopt;
        return val;
    }

private:
    static constexpr int MaxDepth = 64;

    void SkipWs()
    {
        while (_pos < _in.size())
        {
            char const c = _in[_pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
                ++_pos;
            else
                break;
        }
    }

    bool Consume(char expected)
    {
        if (_pos < _in.size() && _in[_pos] == expected)
        {
            ++_pos;
            return true;
        }
        return false;
    }

    std::optional<JsonValue> ParseValue(int depth)
    {
        if (depth > MaxDepth || _pos >= _in.size())
            return std::nullopt;
        char const c = _in[_pos];
        if (c == '{')
            return ParseObject(depth + 1);
        if (c == '[')
            return ParseArray(depth + 1);
        if (c == '"')
        {
            auto s = ParseString();
            if (!s)
                return std::nullopt;
            return JsonValue(std::move(*s));
        }
        if (c == 't' && _in.substr(_pos, 4) == "true")
        {
            _pos += 4;
            return JsonValue(true);
        }
        if (c == 'f' && _in.substr(_pos, 5) == "false")
        {
            _pos += 5;
            return JsonValue(false);
        }
        if (c == 'n' && _in.substr(_pos, 4) == "null")
        {
            _pos += 4;
            return JsonValue(nullptr);
        }
        if (c == '-' || (c >= '0' && c <= '9'))
            return ParseNumber();
        return std::nullopt;
    }

    std::optional<std::string> ParseString()
    {
        if (!Consume('"'))
            return std::nullopt;
        std::string out;
        while (_pos < _in.size())
        {
            char const c = _in[_pos++];
            if (c == '"')
                return out;
            if (c == '\\')
            {
                if (_pos >= _in.size())
                    return std::nullopt;
                char const esc = _in[_pos++];
                switch (esc)
                {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u':
                    {
                        if (_pos + 4 > _in.size())
                            return std::nullopt;
                        uint32_t cp = 0;
                        for (int i = 0; i < 4; ++i)
                        {
                            char const h = _in[_pos++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(10 + h - 'a');
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(10 + h - 'A');
                            else return std::nullopt;
                        }
                        if (cp < 0x80)
                            out.push_back(static_cast<char>(cp));
                        else if (cp < 0x800)
                        {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        else
                        {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        break;
                    }
                    default:
                        return std::nullopt;
                }
            }
            else
                out.push_back(c);
        }
        return std::nullopt;
    }

    std::optional<JsonValue> ParseNumber()
    {
        std::size_t const start = _pos;
        if (_pos < _in.size() && _in[_pos] == '-')
            ++_pos;
        if (_pos >= _in.size() || !(_in[_pos] >= '0' && _in[_pos] <= '9'))
            return std::nullopt;
        while (_pos < _in.size() && _in[_pos] >= '0' && _in[_pos] <= '9')
            ++_pos;
        bool isFloat = false;
        if (_pos < _in.size() && _in[_pos] == '.')
        {
            isFloat = true;
            ++_pos;
            if (_pos >= _in.size() || !(_in[_pos] >= '0' && _in[_pos] <= '9'))
                return std::nullopt;
            while (_pos < _in.size() && _in[_pos] >= '0' && _in[_pos] <= '9')
                ++_pos;
        }
        if (_pos < _in.size() && (_in[_pos] == 'e' || _in[_pos] == 'E'))
        {
            isFloat = true;
            ++_pos;
            if (_pos < _in.size() && (_in[_pos] == '+' || _in[_pos] == '-'))
                ++_pos;
            if (_pos >= _in.size() || !(_in[_pos] >= '0' && _in[_pos] <= '9'))
                return std::nullopt;
            while (_pos < _in.size() && _in[_pos] >= '0' && _in[_pos] <= '9')
                ++_pos;
        }
        std::string_view const token = _in.substr(start, _pos - start);
        if (!isFloat)
        {
            int64_t v = 0;
            auto const res = std::from_chars(token.data(), token.data() + token.size(), v);
            if (res.ec == std::errc() && res.ptr == token.data() + token.size())
                return JsonValue(v);
        }
        try
        {
            std::string tmp(token);
            std::size_t idx = 0;
            double const d = std::stod(tmp, &idx);
            if (idx == tmp.size())
                return JsonValue(d);
        }
        catch (...)
        {
        }
        return std::nullopt;
    }

    std::optional<JsonValue> ParseArray(int depth)
    {
        if (!Consume('['))
            return std::nullopt;
        JsonArray arr;
        SkipWs();
        if (Consume(']'))
            return JsonValue(std::move(arr));
        while (true)
        {
            SkipWs();
            auto elem = ParseValue(depth);
            if (!elem)
                return std::nullopt;
            arr.push_back(std::move(*elem));
            SkipWs();
            if (Consume(']'))
                return JsonValue(std::move(arr));
            if (!Consume(','))
                return std::nullopt;
        }
    }

    std::optional<JsonValue> ParseObject(int depth)
    {
        if (!Consume('{'))
            return std::nullopt;
        JsonObject obj;
        SkipWs();
        if (Consume('}'))
            return JsonValue(std::move(obj));
        while (true)
        {
            SkipWs();
            auto key = ParseString();
            if (!key)
                return std::nullopt;
            SkipWs();
            if (!Consume(':'))
                return std::nullopt;
            SkipWs();
            auto val = ParseValue(depth);
            if (!val)
                return std::nullopt;
            obj.emplace(std::move(*key), std::move(*val));
            SkipWs();
            if (Consume('}'))
                return JsonValue(std::move(obj));
            if (!Consume(','))
                return std::nullopt;
        }
    }

    std::string_view _in;
    std::size_t _pos{ 0 };
};

inline std::optional<JsonValue> ParseJson(std::string_view input)
{
    return JsonParser(input).Parse();
}

} // namespace GuildAdventure

#endif
