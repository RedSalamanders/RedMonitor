#pragma once

#include <atomic>
#include <exception>
#include <filesystem>
#include <optional>
#include <windows.h>

namespace RedSalamanderMonitor::CrashReports
{
inline constexpr ULONG kCrashStackReserve = 64 * 1024;

namespace Detail
{
using WorkerTerminateHandler = void (*)() noexcept;
inline std::atomic<WorkerTerminateHandler> g_workerTerminateHandler{nullptr};
} // namespace Detail

[[nodiscard]] inline HRESULT ReserveCrashStack() noexcept
{
    ULONG bytes = kCrashStackReserve;
    return SetThreadStackGuarantee(&bytes) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

inline void PrepareOwnedWorker() noexcept
{
    // The MSVC terminate handler is registered separately on each thread.
    if (const auto handler = Detail::g_workerTerminateHandler.load(std::memory_order_acquire))
        std::set_terminate(handler);
    if (FAILED(ReserveCrashStack()))
        std::terminate();
}

[[nodiscard]] std::filesystem::path LocalDirectory();
[[nodiscard]] HRESULT Install(const std::filesystem::path& directory);
[[nodiscard]] HRESULT WriteFatalDump(EXCEPTION_POINTERS* exception) noexcept;
LONG WINAPI HandleException(EXCEPTION_POINTERS* exception) noexcept;
void RetainRecent(const std::filesystem::path& directory);
[[nodiscard]] std::optional<std::filesystem::path> TakePendingNotice(const std::filesystem::path& directory, bool interactive);
#if defined(ENABLE_TESTS)
void BeforeNextNoticeReadForTest(bool (*callback)(void*) noexcept, void* context) noexcept;
#endif
} // namespace RedSalamanderMonitor::CrashReports
