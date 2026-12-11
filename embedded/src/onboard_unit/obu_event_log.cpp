#include "obu_event_log.h"

#include <cstdio>

namespace obu
{

    EventLog::EventLog(NowFn now, size_t maxEntries, SinkFn sink)
        : now_(now), maxEntries_(maxEntries), sink_(sink)
    {
    }

    void EventLog::add(const std::string &message)
    {
        const double seconds = now_ ? now_() : 0.0;

        char prefix[32];
        std::snprintf(prefix, sizeof(prefix), "[%.2fs] ", seconds);

        std::string entry = prefix + message;

        if (sink_)
        {
            sink_(entry);
        }

        if (maxEntries_ == 0)
        {
            return;
        }

        entries_.push_back(entry);
        while (entries_.size() > maxEntries_)
        {
            entries_.pop_front();
        }
    }

    std::string EventLog::dump() const
    {
        std::string out;
        for (const auto &entry : entries_)
        {
            out += entry;
            out += '\n';
        }
        return out;
    }

} // namespace obu
