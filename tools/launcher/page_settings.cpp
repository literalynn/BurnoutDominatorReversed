// The Settings page, one group at a time: a row for each setting of tools/launcher_settings.json that settings.ini has,
// with the control its table line asks for; the keys of each PS2 button; what the table does not know.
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
        constexpr float kNumber = 88, kTextBox = 240, kValue = 56, kChip = 30, kChipGap = 6;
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
            const bool number = !option.empty() && std::isdigit(static_cast<unsigned char>(option[0]));
            return (row["key"].text == "launcher_language" ? label : std::string(tr(label))) + (number ? row["unit"].text : "");
        }
        // A list whose last entry, "Custom", opens a box for a number of the player's.
        bool isCustom(const Json &row)
        {
            const std::vector<Json> &options = row["select"].items;
            const std::string current = g.settings.get(row["key"].text);
            return !row["custom"].text.empty() && std::none_of(options.begin(), options.end(), [&](const Json &option) { return option.text == current; });
        }
        std::vector<std::string> optionLabels(const Json &row, const Json &options)
        {
            std::vector<std::string> labels;
            for (const Json &option : options.items)
                labels.push_back(optionLabel(row, option.text));
            return labels;
        }

        std::vector<std::string> selectLabels(const Json &row)
        {
            std::vector<std::string> labels = optionLabels(row, row["select"]);
            if (!row["custom"].text.empty())
                labels.emplace_back(tr("Custom"));
            return labels;
        }

        float controlWidth(const Json &row)
        {
            switch (controlOf(row))
            {
            case kSegments:
                return segmentsWidth(optionLabels(row, row["choice"]));
            case kRange:
                return u(kSlider + kValue);
            case kSelect:
                return dropdownWidth(selectLabels(row)) + (isCustom(row) ? u(kNear + kNumber) : 0);
            case kNumbers:
                return row["and"].text.empty() ? u(kNumber) : u(2 * kNumber + 16) + measure(F(fText), kTimes);
            case kFreeText:
                return u(kTextBox);
            default:
                return u(kToggleW);
            }
        }
        float controlHeight(const Json &row)
        {
            const Control control = controlOf(row);
            return u(control == kRange || control == kToggle ? kToggleH : kControl);
        }

        void numberBox(const std::string &key, float x, float y, const Json &limits)
        {
            Field &f = fieldOf(key);
            const std::string *current = g.settings.find(key);
            if (g_focus != &f && !f.commit && current)
                f.text = *current;
            if (textBox(f, {x, y, u(kNumber), u(kControl)}, "", 0, true))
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
            if (!textBox(f, {x, y, u(kTextBox), u(kControl)}))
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
            print(F(fText), text, x + controlWidth(row) - measure(F(fText), text), y + u(kToggleH / 2), kMute);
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
                if (const int i = segments(key, x, y, optionLabels(row, row["choice"]), indexIn(row["choice"])); i >= 0)
                    saveSetting(key, row["choice"][size_t(i)].text);
                break;
            case kRange:
                rangeSlider(row, key, current, x, y);
                break;
            case kSelect:
            {
                const Json &options = row["select"];
                std::vector<std::string> labels = selectLabels(row);
                const float width = dropdownWidth(labels);
                const bool custom = isCustom(row);
                const size_t other = indexIn(options) < 0 && !custom ? 1 : 0; // a value of the player's own comes first
                if (other)
                    labels.insert(labels.begin(), optionLabel(row, current));
                const int i = dropdown(key, {x, y, width, u(kControl)}, labels, custom ? std::string(tr("Custom")) : optionLabel(row, current));
                if (custom)
                    numberBox(key, x + width + u(kNear), y, row["number"]);
                else if (!row["custom"].text.empty())
                {
                    // The box is gone: what was typed in it, too.
                    Field &f = fieldOf(key);
                    f.commit = false;
                    if (g_focus == &f)
                        g_focus = nullptr;
                }
                if (i >= int(other) && size_t(i) - other < options.items.size())
                    saveSetting(key, options[size_t(i) - other].text);
                else if (i >= int(other) && !custom)
                    saveSetting(key, row["custom"].text);
                break;
            }
            case kNumbers:
                numberBox(key, x, y, row["number"]);
                if (const std::string &second = row["and"].text; !second.empty())
                {
                    const float after = print(F(fText), kTimes, x + u(kNumber + 8), y + u(kControl / 2), kMute);
                    numberBox(second, after + u(8), y, row["number"]);
                }
                break;
            case kFreeText:
                freeText(key, current, x, y);
                break;
            case kToggle:
                if (toggle(key, x, y, current == "true"))
                    saveSetting(key, current == "true" ? "false" : "true");
                break;
            }
        }

        float settingRows(const std::vector<Json> &rows, float x, float y, float w)
        {
            float h = 0;
            for (const Json &setting : rows)
            {
                if (h > 0)
                {
                    rule(x, y + h + u(14), w);
                    h += u(29);
                }
                h += row(x, y + h, w, setting["label"].text, setting["help"].text, controlWidth(setting), controlHeight(setting), [&](float cx, float cy) { drawControl(setting, cx, cy); });
            }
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

        void drawChip(const Chip &chip, Rectangle r, bool over, bool listening)
        {
            const Face &face = F(fSmall);
            const bool plus = chip.index < 0, waits = plus && listening;
            box(r, u(8), waits ? alpha(kRed, 0.16f) : over ? kHover : plus ? kNone : kRaised);
            if (plus)
                outline(r, u(8), waits ? kRed : kTrack);
            if (chip.text.empty()) // the "+"
                return icon(iPlus, {std::round(r.x + r.width / 2), std::round(r.y + r.height / 2)}, over ? kText : kMute, 15);
            print(face, chip.text, r.x + u(11), r.y + r.height / 2, kText);
            if (!plus)
                icon(iCross, {std::round(r.x + r.width - u(14)), std::round(r.y + r.height / 2)}, over ? kText : kFaint, 13);
        }

        // Its keys as chips (a click removes one) and "+", which takes the next key, mouse button or wheel move. A `least`
        // height lines it up with the button beside it.
        float bindRow(const Json &button, float x, float y, float w, float least = 0)
        {
            const std::string &name = button[0].text, &label = button[1].text, &use = button[2].text, key = "key_" + name;
            const std::vector<std::string> inputs = words(g.settings.get(key));
            const bool listening = g_listening == name;
            const Face &face = F(fSmall);
            std::vector<Chip> chips;
            for (size_t i = 0; i < inputs.size(); ++i)
            {
                const std::string text = keyLabel(inputs[i]);
                chips.push_back({text, int(i), std::round(measure(face, text) + u(34))});
            }
            if (inputs.size() < kInputsPerButton)
            {
                const std::string plus(listening ? tr("Press a key or a mouse button") : "");
                chips.push_back({plus, -1, listening ? std::round(measure(face, plus) + u(22)) : u(kChip + 4)});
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
            const float labelH = lineHeight(F(fText)), useH = lineHeight(F(fSmall)), whatH = labelH + (use.empty() ? 0 : useH), pad = u(10);
            const float height = std::max({chipsH, whatH, least - 2 * pad}), whatY = y + pad + (height - whatH) / 2;
            rule(x, y, w);
            print(F(fText), label, x, whatY + labelH / 2, kText);
            print(F(fSmall), use, x, whatY + labelH + useH / 2, kMute);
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
            float h = hint(tr("Up to three keys, mouse buttons or wheel moves for each PS2 button. Press + and then the key to add; click a key to remove it."), x, y, w) + u(14);
            const size_t across = w < u(620) ? 1 : 2;
            const float gap = u(40), column = (w - gap * float(across - 1)) / float(across);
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
            return h - u(10);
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

    namespace
    {
        struct Group
        {
            std::string title;
            std::vector<Json> rows;            // settings...
            std::vector<const Json *> buttons; // ...or the PS2's buttons
        };

        // The table's groups, with what settings.ini has of them, then the settings the table does not know.
        std::vector<Group> groups()
        {
            std::vector<Group> out;
            std::set<std::string> known;
            const auto add = [&](Group group) {
                if (!group.rows.empty() || !group.buttons.empty())
                    out.push_back(std::move(group));
            };
            const auto has = [](const Json &key) { return key.text.empty() || g.settings.find(key.text); };
            const Json &table = g.state["table"];
            for (const Json &column : table["columns"].items)
                for (const Json &listed : column.items)
                {
                    Group group{listed["title"].text, {}, {}};
                    for (const Json &setting : listed["rows"].items)
                        if (has(setting["key"]) && has(setting["and"]))
                        {
                            group.rows.push_back(setting);
                            known.insert({setting["key"].text, setting["and"].text});
                        }
                    add(std::move(group));
                }
            Group keys{std::string(tr("Keyboard and mouse")), {}, {}}, others{std::string(tr("Other")), {}, {}};
            for (const Json &button : table["buttons"].items)
                if (g.settings.find("key_" + button[0].text))
                {
                    keys.buttons.push_back(&button);
                    known.insert("key_" + button[0].text);
                }
            add(std::move(keys));
            Json yes;
            yes.kind = Json::True;
            for (const auto &item : g.settings.values)
                if (!known.count(item.first))
                    others.rows.push_back(jsonObject({{"key", jsonText(item.first)}, {"label", jsonText(item.first)}, {"text", yes}}));
            add(std::move(others));
            return out;
        }
    }

    float settingsPage(float x, float y, float w)
    {
        static size_t shown = 0;
        const float top = y;
        // The game writes settings.ini at its first start; the launcher's own settings are there before.
        y += heading(tr("Settings"), g.settings.fromGame ? tr("Changes are saved at once and apply the next time the game starts. F1 in the game changes the same settings.")
                                                         : tr("The game writes its settings file at its first launch; the settings appear here afterwards."), x, y, w) + u(20);
        const std::vector<Group> all = groups();
        if (all.empty())
            return y - top;
        std::vector<std::string> titles;
        for (const Group &group : all)
            titles.push_back(group.title);
        shown = std::min(shown, all.size() - 1);
        size_t next = shown;
        if (all.size() > 1)
            y += tabs(x, y, w, titles, next) + u(kGap);
        const Group &group = all[shown];
        y += card(x, y, w, "", [&](float cx, float cy, float cw) { return group.buttons.empty() ? settingRows(group.rows, cx, cy, cw) : bindings(group.buttons, cx, cy, cw); });
        shown = next; // after the group's fields ended their edits
        return y - top;
    }
}
