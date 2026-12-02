#pragma once

#include <atomic>
#include <filesystem>
#include <thread>
#include <wil/resource.h>
#include <windows.h>

class SettingsWatcher final
{
public:
    static constexpr UINT ChangedMessage = WM_APP + 0x621;

    SettingsWatcher() = default;
    ~SettingsWatcher() noexcept;
    SettingsWatcher(const SettingsWatcher&)            = delete;
    SettingsWatcher& operator=(const SettingsWatcher&) = delete;

    [[nodiscard]] HRESULT Start(HWND window, const std::filesystem::path& profile) noexcept;
    [[nodiscard]] HRESULT Status() const noexcept;
    void Acknowledge() noexcept;
    void Stop() noexcept;
#if defined(ENABLE_TESTS)
    void DebugSetExaminedEvent(HANDLE event) noexcept
    {
        _debugExamined = event;
    }
    void DebugFailWatchAllocation() noexcept
    {
        _debugFailAllocation = true;
    }
#endif

private:
    void Watch();
    void PostChanged(HRESULT status = S_OK) noexcept;

    std::filesystem::path _profile;
    HWND _window = nullptr;
    wil::unique_event_nothrow _stop;
    std::jthread _worker;
    std::atomic_bool _pending = false;
    std::atomic<HRESULT> _status{S_OK};
#if defined(ENABLE_TESTS)
    HANDLE _debugExamined     = nullptr;
    bool _debugFailAllocation = false;
#endif
};
