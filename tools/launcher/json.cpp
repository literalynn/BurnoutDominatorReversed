#include "json.h"

#include "raylib.h"

#include <cctype>
#include <cstdio>

namespace launcher
{
    // Out of the class: a Json made or destroyed in its body would need Field complete there.
    const Json &Json::none()
    {
        static const Json nothing;
        return nothing;
    }

    const Json &Json::operator[](std::string_view key) const
    {
        for (const auto &field : fields)
            if (field.first == key)
                return field.second;
        return none();
    }

    namespace
    {
        struct JsonReader
        {
            const char *at, *end;

            void space()
            {
                while (at < end && (*at == ' ' || *at == '\n' || *at == '\r' || *at == '\t'))
                    ++at;
            }
            bool take(char c)
            {
                space();
                if (at < end && *at == c)
                {
                    ++at;
                    return true;
                }
                return false;
            }
            unsigned hex4()
            {
                unsigned code = 0;
                for (int i = 0; i < 4 && at < end; ++i, ++at)
                    code = code * 16 + unsigned(std::isdigit(static_cast<unsigned char>(*at)) ? *at - '0' : (*at | 32) - 'a' + 10);
                return code;
            }
            std::string string() // after the opening quote
            {
                std::string out;
                while (at < end && *at != '"')
                {
                    if (*at != '\\')
                    {
                        out += *at++;
                        continue;
                    }
                    if (++at == end)
                        break;
                    const char c = *at++;
                    if (c == 'u')
                    {
                        unsigned code = hex4();
                        if (code >= 0xD800 && code < 0xDC00 && end - at >= 6 && at[0] == '\\' && at[1] == 'u')
                        {
                            at += 2;
                            code = 0x10000 + ((code - 0xD800) << 10) + (hex4() - 0xDC00);
                        }
                        int size = 0;
                        const char *bytes = CodepointToUTF8(int(code), &size);
                        out.append(bytes, size_t(size));
                    }
                    else
                        out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
                }
                if (at < end)
                    ++at;
                return out;
            }
            Json value(int depth)
            {
                Json v;
                space();
                if (at >= end || depth > 64)
                    return v;
                if (*at == '{')
                {
                    ++at;
                    v.kind = Json::Object;
                    if (take('}'))
                        return v;
                    do
                    {
                        if (!take('"'))
                            break;
                        std::string key = string();
                        if (!take(':'))
                            break;
                        v.fields.emplace_back(std::move(key), value(depth + 1));
                    } while (take(','));
                    take('}');
                }
                else if (*at == '[')
                {
                    ++at;
                    v.kind = Json::Array;
                    if (take(']'))
                        return v;
                    do
                        v.items.push_back(value(depth + 1));
                    while (take(','));
                    take(']');
                }
                else if (*at == '"')
                {
                    ++at;
                    v.kind = Json::String;
                    v.text = string();
                }
                else
                {
                    const char *start = at;
                    while (at < end && (std::isalnum(static_cast<unsigned char>(*at)) || *at == '-' || *at == '+' || *at == '.'))
                        ++at;
                    v.text.assign(start, at);
                    v.kind = v.text == "true" ? Json::True : v.text == "false" ? Json::False : v.text == "null" || v.text.empty() ? Json::Null : Json::Number;
                    if (at == start)
                        at = end; // not JSON: stop here
                }
                return v;
            }
        };
    }

    Json parseJson(std::string_view text)
    {
        JsonReader reader{text.data(), text.data() + text.size()};
        return reader.value(0);
    }

    Json jsonText(std::string value)
    {
        Json json;
        json.kind = Json::String;
        json.text = std::move(value);
        return json;
    }

    Json jsonObject(std::vector<Json::Field> fields)
    {
        Json json;
        json.kind = Json::Object;
        json.fields = std::move(fields);
        return json;
    }

    std::string quote(std::string_view text)
    {
        std::string out = "\"";
        for (const char c : text)
        {
            if (c == '"' || c == '\\')
                out += '\\';
            if (static_cast<unsigned char>(c) < 0x20)
            {
                char escaped[8];
                std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
                out += escaped;
            }
            else
                out += c;
        }
        return out + "\"";
    }

    std::string body(std::initializer_list<std::pair<std::string_view, std::string_view>> members)
    {
        std::string out = "{";
        for (const auto &[name, value] : members)
            out += (out.size() > 1 ? ", " : "") + quote(name) + ": " + quote(value);
        return out + "}";
    }
}
