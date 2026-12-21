// The Settings page: a row for each setting of tools/launcher_settings.json that settings.ini has, with the control its
// table line asks for, then the keys of each PS2 button, then what the table does not know.
#include "window.h"

#include "runtime/host_settings.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

namespace launcher
{
    namespace
    {
        constexpr float kBox = 35, kNumber = 84, kTextBox = 220, kSlider = 170, kChip = 28, kChipGap = 6;
        constexpr size_t kInputsPerButton = 3;
        const char *const kTimes = "\xC3\x97"; // ×

        std::deque<std::pair<std::string, Field>> g_fields; // a deque: g_focus points into it
        std::string g_listening;                            // the PS2 button whose "+" waits for a key
        Rectangle g_listenBox{};

        Field &fieldOf(const std::string &key)
        {
            for (auto &item : g_fields)
                if (item.first == key)
                    return item.second;
            return g_fields.emplace_back(key, Field{}).second;
        }

        // --- One setting --------------------------------------------------------------

        enum Control { kToggle, kSegments, kRange, kSelect, kNumbers, kFreeText };

        Control controlOf(const Json &row)
        {
            return row["choice"].list()   ? kSegments
                   : row["range"].list()  ? kRange
                   : row["select"].list() ? kSelect
                   : row["number"].list() ? kNumbers
                   : row["text"].yes()    ? kFreeText
                                          : kToggle;
        }

        std::string capitalized(std::string text)
        {
            if (!text.empty())
                text[0] = char(std::toupper(static_cast<unsigned char>(text[0])));
            return text;
        }

        // An option as shown: translated, but for the launcher's languages, each named in its own.
        std::string optionLabel(const Json &row, const std::string &option)
        {
            const std::string label = capitalized(option);
            return (row["key"].text == "launcher_language" ? label : std::string(tr(label))) + row["unit"].text;
        }
        std::vector<std::string> optionLabels(const Json &row, const Json &options)
        {
            std::vector<std::string> labels;
            for (const Json &option : options.items)
                labels.push_back(optionLabel(row, option.text));
            return labels;
        }

        float controlWidth(const Json &row)
        {
            switch (controlOf(row))
            {
            case kSegments:
                return segmentsWidth(optionLabels(row, row["choice"]));
            case kRange:
                return u(kSlider + 12 + 44);
            case kSelect:
                return dropdownWidth(optionLabels(row, row["select"]), u(10));
            case kNumbers:
                return row["and"].text.empty() ? u(kNumber) : u(2 * kNumber + 16) + measure(F(fText), kTimes);
            case kFreeText:
                return u(kTextBox);
            default:
                return u(38);
            }
        }
        float controlHeight(const Json &row)
        {
            const Control control = controlOf(row);
            return u(control == kRange ? 21 : control == kToggle ? 22 : kBox);
        }

        void numberBox(const std::string &key, float x, float y, const Json &limits)
        {
            Field &f = fieldOf(key);
            const std::string *current = g.settings.find(key);
            if (g_focus != &f && !f.commit && current)
                f.text = *current;
            if (textBox(f, {x, y, u(kNumber), u(kBox)}, "", u(9), 0, true))
            {
                f.text = std::to_string(std::clamp(std::strtoll(f.text.c_str(), nullptr, 10), limits[0].integer(), limits[1].integer()));
                f.caret = std::min(f.caret, f.text.size());
                saveSetting(key, f.text);
            }
        }

        void freeText(const std::string &key, const std::string &current, float x, float y)
        {
            Field &f = fieldOf(key);
            if (g_focus != &f && !f.commit)
                f.text = current;
            if (!textBox(f, {x, y, u(kTextBox), u(kBox)}, "", u(10)))
                return;
            const size_t start = f.text.find_first_not_of(' '), end = f.text.find_last_not_of(' ');
            saveSetting(key, start == std::string::npos ? "" : f.text.substr(start, end - start + 1));
        }

        void rangeSlider(const Json &row, const std::string &key, const std::string &current, float x, float y)
        {
            static double shown; // while it drags
            double at = dragging(key) ? shown : std::strtod(current.c_str(), nullptr);
            if (slider(key, x, y, int(row["range"][0].integer()), int(row["range"][1].integer()), at))
                saveSetting(key, std::to_string(std::lround(at)));
            if (dragging(key))
                shown = at;
            const std::string text = (dragging(key) ? std::to_string(std::lround(at)) : current) + row["unit"].text;
            print(F(fText), text, x + controlWidth(row) - measure(F(fText), text), y + u(10.5f), kMute);
        }

        void drawControl(const Json &row, float x, float y)
        {
            const std::string &key = row["key"].text;
            const std::string current = g.settings.get(key);
            const auto indexIn = [&](const Json &options) {
                const auto &items = options.items;
                const auto at = std::find_if(items.begin(), items.end(), [&](const Json &option) { return option.text == current; });
                return at == items.end() ? -1 : int(at - items.begin());
            };
            switch (controlOf(row))
            {
            case kSegments:
                if (const int i = segments(x, y, optionLabels(row, row["choice"]), indexIn(row["choice"])); i >= 0)
                    saveSetting(key, row["choice"][size_t(i)].text);
                break;
            case kRange:
                rangeSlider(row, key, current, x, y);
                break;
            case kSelect:
            {
                const Json &options = row["select"];
                std::vector<std::string> labels = optionLabels(row, options);
                const size_t other = indexIn(options) < 0 ? 1 : 0; // a value of the player's own comes first
                if (other)
                    labels.insert(labels.begin(), optionLabel(row, current));
                const int i = dropdown(key, {x, y, controlWidth(row), u(kBox)}, labels, optionLabel(row, current));
                if (i >= int(other))
                    saveSetting(key, options[size_t(i) - other].text);
                break;
            }
            case kNumbers:
                numberBox(key, x, y, row["number"]);
                if (const std::string &second = row["and"].text; !second.empty())
                {
                    const float after = print(F(fText), kTimes, x + u(kNumber + 8), y + u(kBox / 2), kMute);
                    numberBox(second, after + u(8), y, row["number"]);
                }
                break;
            case kFreeText:
                freeText(key, current, x, y);
                break;
            case kToggle:
                if (toggle(x, y, current == "true"))
                    saveSetting(key, current == "true" ? "false" : "true");
                break;
            }
        }

        // What it is on the left, its control on the right.
        float settingRow(const Json &row, float x, float y, float w, bool first, bool last)
        {
            const float above = first ? u(2) : u(11), below = last ? 0 : u(11);
            if (!first && g_draw)
                DrawRectangleRec(snap({x, y, w, hairline()}), kLine);
            const float controlW = controlWidth(row), whatW = w - controlW - u(18);
            const std::string &label = row["label"].text, &help = row["help"].text;
            const float labelH = u(21) * float(wrap(F(fText), label, whatW).size());
            const float whatH = labelH + (help.empty() ? 0 : u(2) + u(17.5f) * float(wrap(F(fSmall), help, whatW).size()));
            const float height = std::max(whatH, controlHeight(row)), whatY = y + above + (height - whatH) / 2;
            paragraph(F(fText), label, x, whatY, whatW, u(21), kText);
            if (!help.empty())
                paragraph(F(fSmall), help, x, whatY + labelH + u(2), whatW, u(17.5f), kMute);
            drawControl(row, x + w - controlW, y + above + (height - controlHeight(row)) / 2);
            return above + height + below;
        }

        float settingRows(const std::vector<Json> &rows, float x, float y, float w)
        {
            float h = 0;
            for (size_t i = 0; i < rows.size(); ++i)
                h += settingRow(rows[i], x, y + h, w, i == 0, i + 1 == rows.size());
            return h;
        }

        // --- The keys of a PS2 button --------------------------------------------------

        void saveInputs(const std::string &key, const std::vector<std::string> &inputs)
        {
            std::string text;
            for (const std::string &input : inputs)
                text += (text.empty() ? "" : " ") + input;
            saveSetting(key, text.empty() ? "NONE" : text);
        }

        struct Chip
        {
            std::string text;
            int index; // of the input it removes, -1: the "+"
            float width;
        };

        void dashedBorder(Rectangle r, Color color)
        {
            const float corner = u(7), step = u(6), dash = u(3), line = hairline();
            for (float x = r.x + corner; x < r.x + r.width - corner; x += step)
                for (const float y : {r.y, r.y + r.height - line})
                    DrawRectangleRec(snap({x, y, dash, line}), color);
            for (float y = r.y + corner; y < r.y + r.height - corner; y += step)
                for (const float x : {r.x, r.x + r.width - line})
                    DrawRectangleRec(snap({x, y, line, dash}), color);
        }

        void drawChip(const Chip &chip, Rectangle r, bool over, bool listening)
        {
            const Face &face = F(fNote);
            const bool plus = chip.index < 0, idle = plus && !listening;
            const Color edge = over ? alpha(kRed, 0.6f) : kLine;
            box(r, u(7), plus && listening ? kRed : idle && !over ? kNone : edge, plus && listening ? alpha(kRed, 0.14f) : kRaised);
            if (idle)
                dashedBorder(r, edge);
            const float end = print(face, chip.text, r.x + u(10), r.y + r.height / 2, idle && !over ? kMute : kText);
            if (!plus)
                print(face, kTimes, end + u(7), r.y + r.height / 2, kMute);
        }

        // Its keys as chips (a click removes one) and "+", which takes the next key, mouse button or wheel move. A `least`
        // height lines it up with the button beside it.
        float bindRow(const Json &button, float x, float y, float w, float least = 0)
        {
            const std::string &name = button[0].text, &label = button[1].text, &use = button[2].text, key = "key_" + name;
            const std::vector<std::string> inputs = words(g.settings.get(key));
            const bool listening = g_listening == name;
            const Face &face = F(fNote);
            std::vector<Chip> chips;
            for (size_t i = 0; i < inputs.size(); ++i)
            {
                const std::string text = keyLabel(inputs[i]);
                chips.push_back({text, int(i), std::round(measure(face, text) + u(7) + measure(face, kTimes) + u(20))});
            }
            if (inputs.size() < kInputsPerButton)
            {
                const std::string plus(listening ? tr("Press a key or a mouse button") : "+");
                chips.push_back({plus, -1, std::round(measure(face, plus) + u(20))});
            }

            // Lines of chips, each against the right edge.
            const float whatW = std::max(measure(F(fText), label), measure(F(fSmall), use));
            const float room = std::max(u(60), w - u(18) - std::min(whatW, w * 0.4f));
            struct Line
            {
                std::vector<const Chip *> chips;
                float width = 0;
            };
            std::vector<Line> lines(1);
            for (const Chip &chip : chips)
            {
                if (!lines.back().chips.empty() && lines.back().width + u(kChipGap) + chip.width > room)
                    lines.emplace_back();
                Line &line = lines.back();
                line.width += (line.chips.empty() ? 0 : u(kChipGap)) + chip.width;
                line.chips.push_back(&chip);
            }

            const float chipsH = u(kChip) * float(lines.size()) + u(kChipGap) * float(lines.size() - 1);
            const float whatH = u(21) + (use.empty() ? 0 : u(19.5f)), pad = u(9);
            const float height = std::max({chipsH, whatH, least - 2 * pad}), whatY = y + pad + (height - whatH) / 2;
            if (g_draw)
                DrawRectangleRec(snap({x, y, w, hairline()}), kLine);
            print(F(fText), label, x, whatY + u(10.5f), kText);
            print(F(fSmall), use, x, whatY + u(31), kMute);
            float chipY = y + pad + (height - chipsH) / 2;
            for (const Line &line : lines)
            {
                float chipX = x + w - line.width;
                for (const Chip *chip : line.chips)
                {
                    const Rectangle r = snap({chipX, chipY, chip->width, u(kChip)});
                    if (g_draw)
                        drawChip(*chip, r, hot(r), listening);
                    if (g_draw && chip->index < 0 && listening)
                        g_listenBox = r;
                    if (hit(r))
                    {
                        if (chip->index < 0)
                            g_listening = listening ? "" : name;
                        else
                        {
                            std::vector<std::string> left = inputs;
                            left.erase(left.begin() + chip->index);
                            saveInputs(key, left);
                        }
                    }
                    chipX += chip->width + u(kChipGap);
                }
                chipY += u(kChip + kChipGap);
            }
            return height + 2 * pad;
        }

        float bindings(const std::vector<const Json *> &buttons, float x, float y, float w)
        {
            float h = hint(tr("Up to three keys, mouse buttons or wheel moves for each PS2 button. Press + and then the key to add; click a key to remove it."), x, y, w) + u(6);
            const size_t across = narrow() ? 1 : 2;
            const float gap = u(36), column = (w - gap * float(across - 1)) / float(across);
            for (size_t i = 0; i < buttons.size(); i += across)
            {
                const size_t end = std::min(i + across, buttons.size());
                float height = 0;
                {
                    const Measuring measuring;
                    for (size_t k = i; k < end; ++k)
                        height = std::max(height, bindRow(*buttons[k], x, y, column));
                }
                for (size_t k = i; k < end; ++k)
                    bindRow(*buttons[k], x + float(k - i) * (column + gap), y + h, column, height);
                h += height;
            }
            return h - u(9);
        }
    }

    std::string keyLabel(std::string name)
    {
        if (name.rfind("KP_", 0) == 0)
            name = "KEYPAD_" + name.substr(3);
        else if (name.rfind("MOUSE_WHEEL_", 0) == 0)
            name = "WHEEL_" + name.substr(12);
        std::string out;
        for (size_t start = 0;;)
        {
            const size_t end = std::min(name.find('_', start), name.size());
            std::string word = name.substr(start, end - start);
            if (word.size() > 2 || word == "UP")
                std::transform(word.begin() + 1, word.end(), word.begin() + 1, [](unsigned char c) { return char(std::tolower(c)); });
            out += (out.empty() ? "" : " ") + word;
            if (end == name.size())
                return out;
            start = end + 1;
        }
    }

    std::vector<std::string> words(const std::string &text)
    {
        std::vector<std::string> out;
        for (size_t start = 0; start < text.size();)
        {
            const size_t end = std::min(text.find(' ', start), text.size());
            if (end > start && text.compare(start, end - start, "NONE") != 0)
                out.push_back(text.substr(start, end - start));
            start = end + 1;
        }
        return out;
    }

    void takeBinding()
    {
        if (g_listening.empty())
            return;
        int input = 0;
        if (!IsWindowFocused())
            g_listening.clear();
        else if (!in.keys.empty())
            input = in.keys.front();
        else if (in.wheel != 0)
            input = in.wheel > 0 ? ps2x::kMouseWheelUp : ps2x::kMouseWheelDown;
        else
            for (int b = 0; b < 8 && !input; ++b)
                if (in.pressed[b] && !(b == MOUSE_BUTTON_LEFT && CheckCollisionPointRec(in.mouse, g_listenBox)))
                    input = ps2x::kMouseInput + b;
        if (!input)
            return;
        const std::string key = "key_" + g_listening, name = ps2x::inputName(input);
        std::vector<std::string> inputs = words(g.settings.get(key));
        if (std::find(inputs.begin(), inputs.end(), name) == inputs.end())
            inputs.push_back(name);
        saveInputs(key, inputs);
        g_listening.clear();
        in.keys.clear();
        in.chars.clear();
        in.wheel = 0;
        in.click = false;
    }

    float settingsPage(float x, float y, float w)
    {
        const float top = y;
        if (g.settings.fromGame)
            y += hint(tr("Changes are saved at once and apply the next time the game starts. F1 in the game changes the same settings."), x, y, w) + u(kGap);
        else // the game writes settings.ini at its first start; the launcher's own settings are there before
            y += card(x, y, w, "", [&](float cx, float cy, float cw) {
                return paragraph(F(fText), tr("The game writes its settings file at its first launch; the settings appear here afterwards."), cx, cy - u(1), cw, u(21), kText);
            }) + u(kGap);

        std::set<std::string> known;
        const auto has = [](const Json &key) { return key.text.empty() || g.settings.find(key.text); };
        const Json &table = g.state["table"];
        const float columnW = narrow() ? w : (w - u(kGap)) / 2;
        float columnX = x, columnY = y, bottom = y;
        for (const Json &column : table["columns"].items)
        {
            for (const Json &group : column.items)
            {
                std::vector<Json> rows;
                for (const Json &row : group["rows"].items)
                    if (has(row["key"]) && has(row["and"]))
                    {
                        rows.push_back(row);
                        known.insert({row["key"].text, row["and"].text});
                    }
                if (!rows.empty())
                    columnY += card(columnX, columnY, columnW, group["title"].text, [&](float cx, float cy, float cw) { return settingRows(rows, cx, cy, cw); }) + u(kGap);
            }
            bottom = std::max(bottom, columnY);
            if (!narrow())
                columnX += columnW + u(kGap), columnY = y;
        }
        y = bottom;

        std::vector<const Json *> buttons;
        for (const Json &button : table["buttons"].items)
            if (g.settings.find("key_" + button[0].text))
            {
                buttons.push_back(&button);
                known.insert("key_" + button[0].text);
            }
        if (!buttons.empty())
            y += card(x, y, w, tr("Keyboard and mouse"), [&](float cx, float cy, float cw) { return bindings(buttons, cx, cy, cw); }) + u(kGap);

        std::vector<Json> others;
        Json yes;
        yes.kind = Json::True;
        for (const auto &item : g.settings.values)
            if (!known.count(item.first))
                others.push_back(jsonObject({{"key", jsonText(item.first)}, {"label", jsonText(item.first)}, {"text", yes}}));
        if (!others.empty())
            y += card(x, y, w, tr("Other"), [&](float cx, float cy, float cw) { return settingRows(others, cx, cy, cw); }) + u(kGap);
        return y - top;
    }
}
