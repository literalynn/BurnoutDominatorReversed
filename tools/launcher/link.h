// The connection to tools/launcher.py: commands over HTTP, one at a time and in order, and the stream of its console
// and state changes (/events). Everything it hands back runs in the window's thread, between two frames.
#pragma once

#include "json.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace launcher
{
    using Clock = std::chrono::steady_clock;

    class Link
    {
    public:
        using Answer = std::function<void(const Json &)>; // {"error": ...} when it failed

        // What the event stream tells, in the window's thread.
        struct Events
        {
            std::function<void()> opened, lost;
            std::function<void(const Json &)> message;
        };

        // The address the launcher wrote in its session file; false when there is none.
        bool readSession(const std::filesystem::path &file);
        void useNewAddress(); // a free port and a token of its own, for a launcher to start
        int port() const { return m_port; }
        const std::string &token() const { return m_token; }

        // Starts the threads, which run until the process ends: a Link is never destroyed after this.
        void start(Events events);
        void send(const std::string &command, const std::string &body, Answer done);
        Json post(const std::string &command, const std::string &body, int timeoutMs) const; // and waits for the answer
        void runDelivered();                // what the threads handed over since the last frame
        void wakeAt(Clock::time_point when); // a frame is due then
        void close();                       // the window is closing: nothing wakes it any more

    private:
        struct Command
        {
            std::string name, body;
            Answer done;
        };

        void deliver(std::function<void()> work);
        void runCommands();
        void runAlarm();
        void runEvents(const Events &events);

        int m_port = 0;
        std::string m_token;
        std::mutex m_lock; // of everything below
        std::condition_variable m_commandsReady, m_alarmMoved;
        std::deque<Command> m_commands;
        std::vector<std::function<void()>> m_inbox;
        Clock::time_point m_alarm = Clock::time_point::max();
        bool m_open = false; // the window exists: it can be woken
    };
}
