#include "motion.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace launcher
{
    bool g_still = false;

    namespace
    {
        struct Value
        {
            float now;
            bool used;
        };
        std::unordered_map<std::string, Value> g_values;
        float g_step = 0; // seconds since the last frame
        int g_again = 0;
    }

    void beginMotion()
    {
        g_step = g_again ? std::min(GetFrameTime(), 0.05f) : 0.008f; // after a wait for events, the frame's time is that wait
        g_again = 0;
    }

    int endMotion()
    {
        std::erase_if(g_values, [](const auto &item) { return !item.second.used; });
        for (auto &item : g_values)
            item.second.used = false;
        return g_again;
    }

    void again(int milliseconds) { g_again = g_again ? std::min(g_again, milliseconds) : milliseconds; }

    void jump(const std::string &key, float value) { g_values[key] = {value, true}; }

    float ease(const std::string &key, float target, float time)
    {
        Value &value = g_values.try_emplace(key, Value{target, true}).first->second;
        value.used = true;
        value.now += (target - value.now) * (1 - std::exp(-g_step / time));
        if (g_still || std::abs(target - value.now) < std::max(0.005f, std::abs(target) * 0.001f))
            value.now = target;
        else
            again(8);
        return value.now;
    }
}
