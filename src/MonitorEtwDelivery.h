#pragma once

#include "Document.h"
#include "MonitorDiagnostics.h"
#include "WindowMessages.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <utility>
#include <vector>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/resource.h>
#pragma warning(pop)

namespace RedSalamanderMonitor
{
// The producer retains this inbox, not the view. Revocation and HWND use share
// one lock so a callback already normalizing an event can finish by dropping it.
class MonitorEtwDelivery final
{
public:
    explicit MonitorEtwDelivery(HWND window) noexcept : _window(window)
    {
    }

    MonitorEtwDelivery(const MonitorEtwDelivery&)            = delete;
    MonitorEtwDelivery& operator=(const MonitorEtwDelivery&) = delete;
    MonitorEtwDelivery(MonitorEtwDelivery&&)                 = delete;
    MonitorEtwDelivery& operator=(MonitorEtwDelivery&&)      = delete;

    void Deliver(const Debug::InfoParam& info, const std::wstring& message, DWORD monitorProcessId)
    {
        if (! ShouldAcceptEtwEventForDisplay(info, monitorProcessId))
        {
            return;
        }

        const auto last = message.find_last_not_of(L"\r\n");
        auto text       = message.substr(0, last == std::wstring::npos ? 0u : last + 1u);
#if defined(ENABLE_TESTS)
        if (_beforeQueue)
        {
            _beforeQueue(_beforeQueueContext);
        }
#endif
        Queue(info, std::move(text));
    }

    void Queue(const Debug::InfoParam& info, std::wstring text)
    {
        auto lock = _lock.lock();
        if (! _window)
        {
            return;
        }

        while (_queue.size() >= _limit)
        {
            _queue.pop_front();
            _dropped.fetch_add(1, std::memory_order_relaxed);
        }
        _queue.push_back({info, std::move(text)});
        const auto depth = static_cast<uint64_t>(_queue.size());
        if (depth > _highWater.load(std::memory_order_relaxed))
        {
            _highWater.store(depth, std::memory_order_relaxed);
        }

        if (! _postPending)
        {
            PostBatchLocked();
        }
    }

    void Revoke() noexcept
    {
        auto lock    = _lock.lock();
        _window      = nullptr;
        _postPending = false;
        _queue.clear();
    }

    void SetLimit(size_t limit) noexcept
    {
        auto lock = _lock.lock();
        _limit    = std::max<size_t>(1u, limit);
    }

    [[nodiscard]] size_t Depth() const noexcept
    {
        auto lock = _lock.lock();
        return _queue.size();
    }

    [[nodiscard]] uint64_t Dropped() const noexcept
    {
        return _dropped.load(std::memory_order_relaxed);
    }

    [[nodiscard]] uint64_t HighWater() const noexcept
    {
        return _highWater.load(std::memory_order_relaxed);
    }

    [[nodiscard]] std::vector<Document::InfoLineInput> TakeBatch(size_t maximum, size_t& depth)
    {
        std::vector<Document::InfoLineInput> batch;
        auto lock          = _lock.lock();
        depth              = _queue.size();
        const size_t count = std::min(maximum, depth);
        batch.reserve(count);
        for (size_t index = 0; index < count; ++index)
        {
            batch.push_back(std::move(_queue.front()));
            _queue.pop_front();
        }
        return batch;
    }

    [[nodiscard]] bool FinishBatch(size_t& remaining) noexcept
    {
        auto lock = _lock.lock();
        remaining = _queue.size();
        PostBatchLocked();
        return _postPending;
    }

#if defined(ENABLE_TESTS)
    // Set on the owning thread before starting the fixture producer.
    void DebugBeforeQueue(void (*callback)(void*) noexcept, void* context) noexcept
    {
        _beforeQueue        = callback;
        _beforeQueueContext = context;
    }
#endif

private:
    void PostBatchLocked() noexcept
    {
        // PostMessageW is asynchronous. Keeping it inside the lock prevents
        // a post from escaping after the owner has revoked the window.
        _postPending = _window && ! _queue.empty() && PostMessageW(_window, WndMsg::kColorTextViewEtwBatch, 0, 0) != FALSE;
    }

    mutable wil::critical_section _lock;
    HWND _window;
    std::deque<Document::InfoLineInput> _queue;
    size_t _limit     = 4'096u;
    bool _postPending = false;
    std::atomic<uint64_t> _dropped{0};
    std::atomic<uint64_t> _highWater{0};
#if defined(ENABLE_TESTS)
    void (*_beforeQueue)(void*) noexcept = nullptr;
    void* _beforeQueueContext            = nullptr;
#endif
};
} // namespace RedSalamanderMonitor
