#pragma once

#include <Windows.h>
#include <lstate.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>
#include <unordered_map>

class GCPauseGuard
{
  public:
    explicit GCPauseGuard(lua_State* L, int graceMs = 0) : g(L ? L->global : nullptr), grace(graceMs)
    {
        if (!g)
            return;
        Shared& s = shared();
        std::call_once(s.started,
                       [&s]()
                       {
                           try
                           {
                               std::thread(watch).detach();
                               s.watching = true;
                           }
                           catch (...)
                           {
                           }
                       });
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto [entry, fresh] = s.pauses.try_emplace(g);
        Pause& p = entry->second;
        if (fresh)
        {
            p.id = ++s.nextId;
            p.saved = g->GCthreshold;
            p.start = p.until = Clock::now();
        }
        ++p.holders;
        id = p.id;
        g->GCthreshold = SIZE_MAX;
    }
    ~GCPauseGuard()
    {
        release();
    }
    GCPauseGuard(const GCPauseGuard&) = delete;
    GCPauseGuard& operator=(const GCPauseGuard&) = delete;

    void release()
    {
        if (!g)
            return;
        Shared& s = shared();
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto entry = s.pauses.find(g);
        if (entry != s.pauses.end() && entry->second.id == id)
        {
            Pause& p = entry->second;
            --p.holders;
            const auto now = Clock::now();
            if (grace > 0 && s.watching)
                p.until = (std::max)(p.until, (std::min)(now + std::chrono::milliseconds(grace), p.start + kLongestGrace));
            if (p.holders <= 0 && now >= p.until)
            {
                resume(g, p);
                s.pauses.erase(entry);
            }
        }
        g = nullptr;
    }

    static void forget()
    {
        Shared& s = shared();
        std::lock_guard<std::mutex> lock(s.mutex);
        s.pauses.clear();
    }

  private:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds kLongestGrace{1000};
    static constexpr std::chrono::milliseconds kAbandoned{10000};

    struct Pause
    {
        std::uint64_t id = 0;
        size_t saved = 0;
        int holders = 0;
        Clock::time_point start{};
        Clock::time_point until{};
    };
    struct Shared
    {
        std::mutex mutex;
        std::unordered_map<global_State*, Pause> pauses;
        std::uint64_t nextId = 0;
        std::once_flag started;
        bool watching = false;
    };

    static Shared& shared()
    {
        static Shared* s = new Shared;
        return *s;
    }
    static void resume(global_State* state, const Pause& p)
    {
        __try
        {
            if (state->GCthreshold == SIZE_MAX)
                state->GCthreshold = p.saved;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }
    static void watch()
    {
        Shared& s = shared();
        for (;;)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            std::lock_guard<std::mutex> lock(s.mutex);
            const auto now = Clock::now();
            for (auto entry = s.pauses.begin(); entry != s.pauses.end();)
            {
                const Pause& p = entry->second;
                if ((p.holders <= 0 && now >= p.until) || now >= p.start + kAbandoned)
                {
                    resume(entry->first, p);
                    entry = s.pauses.erase(entry);
                }
                else
                    ++entry;
            }
        }
    }

    global_State* g;
    int grace;
    std::uint64_t id = 0;
};
