// JSON as tools/launcher.py writes it, and the little the window sends back.
#pragma once

#include <cstdlib>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace launcher
{
    struct Json
    {
        enum Kind { Null, False, True, Number, String, Array, Object } kind = Null;
        std::string text; // a string's value, a number as written
        std::vector<Json> items;
        struct Field; // not std::pair: a pair may not hold the incomplete Json (libstdc++ with Clang refuses it)
        std::vector<Field> fields;

        const Json &operator[](std::string_view key) const;
        const Json &operator[](size_t index) const { return index < items.size() ? items[index] : none(); }
        static const Json &none();
        bool yes() const { return kind == True; }
        bool list() const { return kind == Array; }
        long long integer() const { return kind == Number ? std::strtoll(text.c_str(), nullptr, 10) : 0; }
    };

    struct Json::Field
    {
        std::string first;
        Json second;
        Field(std::string key, Json value) : first(std::move(key)), second(std::move(value)) {}
    };

    Json parseJson(std::string_view text);
    Json jsonText(std::string value);
    Json jsonObject(std::vector<Json::Field> fields);

    std::string quote(std::string_view text); // as a JSON string
    // {"name": "text", ...}: what a command takes.
    std::string body(std::initializer_list<std::pair<std::string_view, std::string_view>> members);
}
