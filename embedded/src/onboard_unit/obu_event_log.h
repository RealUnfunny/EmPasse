#pragma once

#include <cstddef>
#include <deque>
#include <functional>
#include <string>

namespace obu
{

    // Bounded UNIX-dmesg-style event ring buffer used by the OBU console.
    class EventLog
    {
    public:
        using NowFn = std::function<double()>;
        using SinkFn = std::function<void(const std::string &)>;

        explicit EventLog(NowFn now = NowFn(), size_t maxEntries = 20,
                          SinkFn sink = SinkFn());

        void add(const std::string &message);

        const std::deque<std::string> &entries() const { return entries_; }

        // Each entry followed by a newline, matching the original CLI output.
        std::string dump() const;

        void clear() { entries_.clear(); }

    private:
        NowFn now_;
        size_t maxEntries_;
        SinkFn sink_;
        std::deque<std::string> entries_;
    };

} // namespace obu
