#define REDMONITOR_DEFINE_PROVIDER
#include <RedMonitor/Application.h>

#define REDSAL_DEFINE_TRACE_PROVIDER
#include "EtwListener.h"
#include "Helpers.h"
#include "TestSupport/TestSupport.Tests.FailureReports.h"

#include <atomic>
#include <cstdio>
#include <intrin.h>
#include <mutex>
#include <string>
#include <thread>

namespace
{
[[nodiscard]] size_t CommittedStackSpan() noexcept
{
    MEMORY_BASIC_INFORMATION stack{};
    if (! VirtualQuery(_AddressOfReturnAddress(), &stack, sizeof(stack)))
        return 0;
    ULONG_PTR lower = 0;
    ULONG_PTR upper = 0;
    GetCurrentThreadStackLimits(&lower, &upper);
    for (auto cursor = reinterpret_cast<ULONG_PTR>(stack.AllocationBase); cursor < upper;)
    {
        MEMORY_BASIC_INFORMATION region{};
        if (! VirtualQuery(reinterpret_cast<const void*>(cursor), &region, sizeof(region)) || region.AllocationBase != stack.AllocationBase)
            return 0;
        if (region.State == MEM_COMMIT && (region.Protect & PAGE_GUARD) == 0)
            return upper - cursor;
        const auto next = reinterpret_cast<ULONG_PTR>(region.BaseAddress) + region.RegionSize;
        if (next <= cursor)
            return 0;
        cursor = next;
    }
    return 0;
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    RedSalamander::TestSupport::RouteFailureReportsAwayFromDialogs();
    if (argc == 2 && std::wcscmp(argv[1], L"--failure-report-self-test") == 0)
        return RedSalamander::TestSupport::RunFailureReportRoutingSelfTest();
    RedMonitor::Application provider(L"RedPrism");
    if (provider.Status() != ERROR_SUCCESS)
    {
        return 1;
    }
    struct State
    {
        State() = default;

        State(const State&)            = delete;
        State& operator=(const State&) = delete;
        State(State&&)                 = delete;
        State& operator=(State&&)      = delete;

        std::wstring expected = L"[RedPrism] RedMonitor roundtrip \u00e9\u65e5\U0001F642";
        std::wstring expectedLong;
        wil::unique_event received;
        std::atomic<bool> valid{true};
        unsigned required = 1u;
        unsigned seen     = 0u; // The ETW consumer invokes callbacks serially on one worker.
        std::atomic<DWORD> producerThread{GetCurrentThreadId()};
        std::atomic<DWORD> producerProcess{GetCurrentProcessId()};
    };
    // Bounded Stop may detach shared callback state; the callback owns everything it accesses.
    const auto state                 = std::make_shared<State>();
    const bool childMode             = argc == 3;
    constexpr size_t kRemainingUnits = RedMonitor::kMaxMessageCodeUnits - std::wstring_view(L"[RedPrism] ").size();
    if (childMode)
        state->expected = L"[" + std::wstring(argv[2]) + L"] diagnostic probe \u00e9\u65e5\U0001F642";
    else
    {
        state->expectedLong = L"[RedPrism] " + std::wstring(kRemainingUnits, L'\u65e5');
        state->required     = 3u;
    }
    state->received.create();
    EtwListener listener;
    if (! listener.Start(
            [state](const Debug::InfoParam& info, const std::wstring& message)
    {
        const unsigned match = message == state->expected ? 1u : (! state->expectedLong.empty() && message == state->expectedLong ? 2u : 0u);
        if (match)
        {
            if (info.processID != state->producerProcess || info.threadID != state->producerThread || info.type != Debug::InfoParam::Type::Warning ||
                (info.time.dwLowDateTime == 0 && info.time.dwHighDateTime == 0))
                state->valid.store(false);
            state->seen |= match;
            if (state->seen == state->required)
                state->received.SetEvent();
        }
    },
            2'000u))
    {
        std::fprintf(stderr, "ETW session unavailable: %lu\n", listener.GetLastErrorCode());
        return 2;
    }
    wil::unique_handle child;
    if (childMode)
    {
        std::wstring command = L"\"" + std::wstring(argv[1]) + L"\" --redmonitor-probe";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (! CreateProcessW(argv[1], command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process))
            return 5;
        child.reset(process.hProcess);
        wil::unique_handle thread(process.hThread);
        state->producerProcess = process.dwProcessId;
        state->producerThread  = process.dwThreadId;
        if (ResumeThread(thread.get()) == static_cast<DWORD>(-1))
        {
            TerminateProcess(child.get(), 6); // Only this newly created suspended test probe is owned here.
            return 6;
        }
    }
    else
    {
        if (! provider.IsEnabled())
            return 3;

        std::string largeUtf8;
        largeUtf8.reserve(kRemainingUnits * 3);
        for (size_t index = 0; index < kRemainingUnits; ++index)
            largeUtf8.append("\xe6\x97\xa5");
        const std::string tooManyUnits(kRemainingUnits + 1, 'a');

        bool wrote = false;
        std::jthread producer([&]
        {
            state->producerThread  = GetCurrentThreadId();
            const auto before      = CommittedStackSpan();
            const auto shortResult = provider.WriteUtf8(RedMonitor::Severity::Warning, "RedMonitor roundtrip \xc3\xa9\xe6\x97\xa5\xf0\x9f\x99\x82");
            const auto afterShort  = CommittedStackSpan();
            const auto longResult  = provider.WriteUtf8(RedMonitor::Severity::Warning, largeUtf8);
            const auto afterLong   = CommittedStackSpan();
            std::printf("ETW producer stack committed bytes at page granularity: before=%zu short=%zu maximum=%zu\n", before, afterShort, afterLong);
            wrote = before != 0 && afterShort >= before && afterLong >= afterShort && shortResult == ERROR_SUCCESS && longResult == ERROR_SUCCESS &&
                    provider.WriteUtf8(RedMonitor::Severity::Warning, tooManyUnits) == ERROR_BUFFER_OVERFLOW &&
                    provider.WriteUtf8(RedMonitor::Severity::Warning, "\xc0\x80") == ERROR_NO_UNICODE_TRANSLATION;
        });
        producer.join();
        if (! wrote)
            return 3;
    }
    const DWORD wait = WaitForSingleObject(state->received.get(), 8000);
    listener.Stop();
    if (child)
    {
        if (WaitForSingleObject(child.get(), 8000) != WAIT_OBJECT_0)
        {
            TerminateProcess(child.get(), 7); // The test's own probe, never an independently launched app.
            WaitForSingleObject(child.get(), 2000);
            return 7;
        }
        DWORD code{};
        if (! GetExitCodeProcess(child.get(), &code) || code != 0)
            return 8;
    }
    if (wait != WAIT_OBJECT_0 || ! state->valid.load())
    {
        std::fputs("ETW roundtrip metadata/text mismatch or timeout\n", stderr);
        return 4;
    }
    std::puts("PASS: real ETW roundtrip with exact Unicode, severity, PID, TID and timestamp");
    return 0;
}
