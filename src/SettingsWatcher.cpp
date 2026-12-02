#include "SettingsWatcher.h"
#include "CrashReports.h"
#include "SettingsStore.h"

#include <new>
#include <system_error>
#include <utility>

namespace
{
using unique_change_notification      = wil::unique_any<HANDLE, decltype(&::FindCloseChangeNotification), ::FindCloseChangeNotification>;
constexpr DWORD kFileChanges          = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
constexpr DWORD kDebounceMilliseconds = 100;

[[nodiscard]] unique_change_notification OpenChangeNotification(const std::filesystem::path& directory, DWORD filter) noexcept
{
    const HANDLE handle = FindFirstChangeNotificationW(directory.c_str(), FALSE, filter);
    return unique_change_notification{handle != INVALID_HANDLE_VALUE ? handle : nullptr};
}

[[nodiscard]] unique_change_notification OpenParentNotification(const std::filesystem::path& directory)
{
    for (auto parent = directory.parent_path(); ! parent.empty();)
    {
        auto notification = OpenChangeNotification(parent, FILE_NOTIFY_CHANGE_DIR_NAME);
        if (notification)
        {
            return notification;
        }
        auto next = parent.parent_path();
        if (next == parent)
        {
            break;
        }
        parent = std::move(next);
    }
    return {};
}
} // namespace

SettingsWatcher::~SettingsWatcher() noexcept
{
    Stop();
}

HRESULT SettingsWatcher::Start(HWND window, const std::filesystem::path& profile) noexcept
{
    Stop();
    if (! window || ! profile.is_absolute() || profile.filename().empty())
    {
        return E_INVALIDARG;
    }
    try
    {
        _window  = window;
        _profile = profile;
        _stop.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (! _stop)
        {
            const DWORD error = GetLastError();
            Stop();
            return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
        }
        _worker = std::jthread([this]() noexcept
        {
            RedSalamanderMonitor::CrashReports::PrepareOwnedWorker();
            try
            {
                Watch();
            }
            catch (const std::bad_alloc&)
            {
                std::terminate();
            }
        });
        return S_OK;
    }
    catch (const std::system_error&)
    {
        Stop();
        return E_FAIL;
    }
}

HRESULT SettingsWatcher::Status() const noexcept
{
    return _status.load(std::memory_order_acquire);
}

void SettingsWatcher::Acknowledge() noexcept
{
    _pending.store(false, std::memory_order_release);
}

void SettingsWatcher::Stop() noexcept
{
    if (_stop)
    {
        SetEvent(_stop.get());
    }
    if (_worker.joinable())
    {
        _worker.join();
    }
    _stop.reset();
    _profile.clear();
    _window = nullptr;
    _status.store(S_OK, std::memory_order_release);
    Acknowledge();
}

void SettingsWatcher::Watch()
{
#if defined(ENABLE_TESTS)
    if (std::exchange(_debugFailAllocation, false))
        throw std::bad_alloc();
#endif
    const auto directory = _profile.parent_path();
    unique_change_notification parent;
    unique_change_notification files;
    const auto arm = [&]
    {
        parent = OpenParentNotification(directory);
        files  = OpenChangeNotification(directory, kFileChanges);
        if (! files && parent)
        {
            // An intermediate directory may have appeared while finding its nearest ancestor.
            // Enroll once more with the first watcher still live during the search.
            if (auto closer = OpenParentNotification(directory))
                parent = std::move(closer);
            files = OpenChangeNotification(directory, kFileChanges);
        }
    };

    Common::Settings::SettingsFileStamp lastStamp;
    HRESULT lastStatus        = E_PENDING;
    const auto publishVersion = [&]
    {
        Common::Settings::SettingsFileStamp stamp;
        const HRESULT status = Common::Settings::TryGetSettingsFileStampAt(_profile, stamp);
        if (status != lastStatus || (status == S_OK && stamp != lastStamp))
        {
            lastStatus = status;
            lastStamp  = stamp;
            PostChanged();
        }
#if defined(ENABLE_TESTS)
        if (_debugExamined)
            SetEvent(_debugExamined);
#endif
    };

    arm();
    if (parent || files)
        publishVersion();
    while (parent || files)
    {
        const HANDLE first = parent ? parent.get() : files.get();
        const HANDLE handles[]{_stop.get(), first, files.get()};
        const DWORD count = parent && files ? 3U : 2U;
        const DWORD wake  = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
        if (wake == WAIT_OBJECT_0)
        {
            return;
        }
        if (wake < WAIT_OBJECT_0 + 1 || wake >= WAIT_OBJECT_0 + count)
        {
            PostChanged(wake == WAIT_FAILED ? HRESULT_FROM_WIN32(GetLastError()) : E_FAIL);
            return;
        }
        if ((parent && wake == WAIT_OBJECT_0 + 1) || ! FindNextChangeNotification(files.get()))
        {
            arm();
        }
        if (WaitForSingleObject(_stop.get(), kDebounceMilliseconds) != WAIT_TIMEOUT)
        {
            return;
        }
        publishVersion();
    }
    PostChanged(HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND));
}

void SettingsWatcher::PostChanged(HRESULT status) noexcept
{
    _status.store(status, std::memory_order_release);
    if (! _pending.exchange(true, std::memory_order_acq_rel) && ! PostMessageW(_window, ChangedMessage, 0, 0))
    {
        Acknowledge();
    }
}
