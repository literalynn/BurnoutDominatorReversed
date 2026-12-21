#include "link.h"

#include "system.h"

#include <fstream>
#include <iterator>
#include <thread>
#include <utility>

extern "C" void glfwPostEmptyEvent(void); // GLFW, inside raylib: wakes the window from another thread

namespace launcher
{
    bool Link::readSession(const std::filesystem::path &file)
    {
        std::ifstream stream(file, std::ios::binary);
        const Json session = parseJson(std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()));
        m_port = int(session["port"].integer());
        m_token = session["token"].text;
        return m_port > 0 && !m_token.empty();
    }

    void Link::useNewAddress()
    {
        m_port = sys::freePort();
        m_token = sys::randomToken();
    }

    void Link::start(Events events)
    {
        m_open = true;
        std::thread([this] { runCommands(); }).detach();
        std::thread([this] { runAlarm(); }).detach();
        std::thread([this, events = std::move(events)] { runEvents(events); }).detach();
    }

    void Link::close()
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        m_open = false;
    }

    void Link::deliver(std::function<void()> work)
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        m_inbox.push_back(std::move(work));
        if (m_open)
            glfwPostEmptyEvent();
    }

    void Link::runDelivered()
    {
        std::vector<std::function<void()>> work;
        {
            const std::lock_guard<std::mutex> hold(m_lock);
            work.swap(m_inbox);
        }
        for (const auto &task : work)
            task();
    }

    void Link::wakeAt(Clock::time_point when)
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (when < m_alarm)
        {
            m_alarm = when;
            m_alarmMoved.notify_one();
        }
    }

    Json Link::post(const std::string &command, const std::string &body, int timeoutMs) const
    {
        const std::string request = "POST /api/" + command + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(m_port) +
                                    "\r\nX-BDR-Token: " + m_token + "\r\nContent-Type: application/json\r\nContent-Length: " +
                                    std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
        std::string response;
        sys::exchange(m_port, request, timeoutMs, [&](const char *data, size_t size) {
            response.append(data, size);
            return true;
        });
        const size_t start = response.find("\r\n\r\n");
        if (start == std::string::npos || response.compare(0, 12, "HTTP/1.1 200") != 0)
            return jsonObject({{"error", jsonText("The launcher does not answer.")}});
        return parseJson(std::string_view(response).substr(start + 4));
    }

    void Link::send(const std::string &command, const std::string &body, Answer done)
    {
        if (command == "browse" || command == "browse-saves") // a dialog: the other commands do not wait for it
        {
            std::thread([this, command, body, done = std::move(done)] {
                Json answer = post(command, body, 0);
                deliver([done, answer = std::move(answer)] { done(answer); });
            }).detach();
            return;
        }
        const std::lock_guard<std::mutex> hold(m_lock);
        if (command == "state" && !m_commands.empty() && m_commands.back().name == "state")
            return; // one is already waiting
        m_commands.push_back({command, body, std::move(done)});
        m_commandsReady.notify_one();
    }

    void Link::runCommands()
    {
        for (;;)
        {
            std::unique_lock<std::mutex> hold(m_lock);
            m_commandsReady.wait(hold, [&] { return !m_commands.empty(); });
            Command command = std::move(m_commands.front());
            m_commands.pop_front();
            hold.unlock();
            Json answer = post(command.name, command.body, 120000);
            deliver([done = std::move(command.done), answer = std::move(answer)] { done(answer); });
        }
    }

    void Link::runAlarm()
    {
        std::unique_lock<std::mutex> hold(m_lock);
        for (;;)
        {
            if (m_alarm == Clock::time_point::max())
                m_alarmMoved.wait(hold);
            else if (m_alarmMoved.wait_until(hold, m_alarm) == std::cv_status::timeout && Clock::now() >= m_alarm)
            {
                m_alarm = Clock::time_point::max();
                if (m_open)
                    glfwPostEmptyEvent();
            }
        }
    }

    // "data: {...}" blocks, and a comment every two seconds that keeps the connection checked.
    void Link::runEvents(const Events &events)
    {
        const std::string request = "GET /events?t=" + m_token + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(m_port) + "\r\n\r\n";
        for (;;)
        {
            std::string buffer;
            bool open = false;
            sys::exchange(m_port, request, 10000, [&](const char *data, size_t size) {
                buffer.append(data, size);
                if (!open)
                {
                    const size_t head = buffer.find("\r\n\r\n");
                    if (head == std::string::npos)
                        return buffer.size() < 65536;
                    if (buffer.compare(0, 12, "HTTP/1.1 200") != 0)
                        return false;
                    buffer.erase(0, head + 4);
                    open = true;
                    deliver(events.opened);
                }
                for (size_t end; (end = buffer.find("\n\n")) != std::string::npos; buffer.erase(0, end + 2))
                    if (buffer.compare(0, 6, "data: ") == 0)
                        deliver([&events, message = parseJson(std::string_view(buffer).substr(6, end - 6))] { events.message(message); });
                return true;
            });
            deliver(events.lost); // also wakes the window while the launcher cannot be reached
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
}
