// What the window shows: the launcher's last state, the console, the settings, and the pages that draw them.
#pragma once

#include "json.h"
#include "link.h"
#include "widgets.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace launcher
{
    enum Page { kPlay, kSettings, kMods, kUpdates, kConsole, kPages };

    // settings.ini in file order, then the launcher's own settings, as the last state gave them.
    struct Settings
    {
        std::vector<std::pair<std::string, std::string>> values;
        bool fromGame = false; // settings.ini has some: the game started once
        long long stamp = -1;  // settings.ini's date, so that an older answer does not undo a newer change

        const std::string *find(std::string_view key) const;
        std::string get(std::string_view key) const; // "" when there is none
        void read(const Json &items, long long newStamp);
    };

    // The console's lines. A program's output comes in pieces: the last line may still be open.
    struct Console
    {
        std::vector<std::string> lines;
        bool open = false, atEnd = true;
        float scroll = 0;

        void append(std::string_view text);
        void clear() { lines.clear(), open = false; }
    };

    struct Window
    {
        Link *link = nullptr;
        Json state;                    // what tools/launcher.py answers to "state"
        bool have = false;             // it answered once
        bool connected = false;        // the event stream is open
        bool restart = false;          // an update changed this program: it must start again
        std::intptr_t backend = 0;     // the launcher this window started, 0 when it found one running
        int stopped = -1;              // its exit code once it ended
        std::string program;           // this program's file (Windows): an update replaces it
        std::filesystem::file_time_type programTime{};

        Page page = kPlay, nextPage = kPlay;
        Console console;
        Settings settings;
        Field iso;
        std::string profile;   // the one selected here
        bool checking = false; // for updates
        Texture2D icon{};
    };
    extern Window g;

    Link::Events events(); // what the window does with the event stream
    void frame();

    // --- What the pages share --------------------------------------------------------

    void toast(const std::string &text, Icon symbol = iCheck); // a message at the bottom of the window for a few seconds
    void go(Page page);                                        // from the next frame
    bool busy();     // something runs: an installation, the game, an update
    bool playing();  // the game does
    int progress();  // how far it is, in percent; -1 when it does not say
    int step();      // the installation's step it is at, -1 for none

    // The launcher's language: the English text's line in the table that comes with the state, else the English text.
    // The view lasts until the next state, which comes between frames.
    std::string_view tr(std::string_view english);
    std::string tr(std::string_view english, const std::string &word); // `word` in place of its {}

    // A command of tools/launcher.py; `then` is not called when it failed (its error is shown).
    void api(const std::string &command, const std::string &body = "{}", Link::Answer then = {});
    // One that answers the new state, which the window then shows.
    void act(const std::string &command, const std::string &body = "{}", Link::Answer then = {});
    void saveSetting(const std::string &key, const std::string &value);

    // These return their height.
    float hint(std::string_view text, float x, float y, float w); // small and muted, under a control
    float heading(std::string_view title, std::string_view text, float x, float y, float w); // a page's title, and what it is for

    // --- The pages: each lays itself out from (x, y) in width w and returns its height -----

    float playPage(float x, float y, float w);
    void consolePage(float x, float y, float w, float bottom); // as high as the window: its lines scroll
    float settingsPage(float x, float y, float w);
    float modsPage(float x, float y, float w);
    float updatesPage(float x, float y, float w);

    void takeBinding();                              // gives the next key or button to the PS2 button that waits for one
    std::string keyLabel(std::string name);          // "LEFT_SHIFT" -> "Left Shift"
    std::vector<std::string> words(const std::string &text); // "A NONE B" -> A, B
}
