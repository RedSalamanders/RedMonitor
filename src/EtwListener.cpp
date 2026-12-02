#include "EtwListener.h"
#include "CrashReports.h"
#include "Helpers.h" // For Debug::InfoParam definition
#include <exception>
#include <new>
#include <system_error>
#include <vector>

#pragma warning(push)
// WIL: C4625 (copy ctor deleted), C4626 (copy assign deleted), C5026 (move ctor deleted), C5027 (move assign deleted)
#pragma warning(disable : 4625 4626 5026 5027)
#include <wil/resource.h>
#pragma warning(pop)

struct EtwListener::CallbackState final
{
    explicit CallbackState(EventCallback callbackIn) : callback(std::move(callbackIn))
    {
    }

    CallbackState(const CallbackState&)            = delete;
    CallbackState& operator=(const CallbackState&) = delete;
    CallbackState(CallbackState&&)                 = delete;
    CallbackState& operator=(CallbackState&&)      = delete;

    EventCallback callback;
    std::atomic<bool> accepting{true};
    std::atomic<bool> running{false};
    std::atomic<bool> callbackFailureLogged{false};
    std::atomic<ULONG> buffersProcessed{0};
    std::atomic<ULONG> eventsProcessed{0};
    std::atomic<ULONG> eventsLost{0};
#if defined(ENABLE_TESTS)
    std::shared_ptr<void> debugTraceContext;
#endif
};

namespace
{
struct SessionProperties final
{
    EVENT_TRACE_PROPERTIES properties{};
    // The local session name contains a fixed prefix, a DWORD PID and an unsigned counter.
    wchar_t loggerName[64]{};

    SessionProperties() noexcept
    {
        properties.Wnode.BufferSize = sizeof(SessionProperties);
        properties.LoggerNameOffset = offsetof(SessionProperties, loggerName);
    }
};
} // namespace

EtwListener::EtwListener() : _sessionHandle(INVALID_PROCESSTRACE_HANDLE), _traceHandle(INVALID_PROCESSTRACE_HANDLE)
{
}

EtwListener::~EtwListener()
{
    Stop();
}

bool EtwListener::Start(EventCallback callback, ULONG enableTimeoutMs)
{
    _lastErrorCode = ERROR_SUCCESS;
    _lastError.clear();

    if (_workerThread.joinable() || _sessionHandle != INVALID_PROCESSTRACE_HANDLE || _traceHandle != INVALID_PROCESSTRACE_HANDLE)
    {
        _lastError     = L"Listener is already running";
        _lastErrorCode = ERROR_ALREADY_EXISTS;
        return false;
    }

    if (! callback)
    {
        _lastError     = L"Callback function is null";
        _lastErrorCode = ERROR_INVALID_PARAMETER;
        return false;
    }

    auto callbackState = std::make_shared<CallbackState>(std::move(callback));

    // Each instance owns a unique session. Never stop a session merely because its name matches.
    static std::atomic<unsigned long> nextSession{0};
    _sessionName = std::format(L"RedMonitor_{}_{}", GetCurrentProcessId(), nextSession.fetch_add(1));
    SessionProperties session;
    auto* props = &session.properties;
    // Create new session properties with optimized buffer configuration
    // Buffer settings tuned for high-frequency event generation:
    //   MinimumBuffers: 8 (vs. default 4) for better baseline capacity
    //   MaximumBuffers: 128 (vs. 64) to handle burst traffic
    //   BufferSize: 256 KB (vs. default 64 KB) for reduced overhead
    //   Total capacity: 8-32 MB (vs. previous 256 KB-4 MB)
    props->Wnode.Flags         = WNODE_FLAG_TRACED_GUID;
    props->Wnode.ClientContext = 1;                                       // Use QPC for timestamp
    props->Wnode.Guid          = GUID{0, 0, 0, {0, 0, 0, 0, 0, 0, 0, 0}}; // GUID_NULL equivalent
    props->LogFileMode         = EVENT_TRACE_REAL_TIME_MODE;
    props->BufferSize          = 256; // 256 KB per buffer (increased from default 64 KB)
    props->MinimumBuffers      = 8;   // Increased from 4
    props->MaximumBuffers      = 128; // Increased from 64
    props->FlushTimer          = 1;   // Flush every second
    wcscpy_s(session.loggerName, _sessionName.c_str());

    // Start the trace session
    ULONG result = StartTrace(&_sessionHandle, _sessionName.c_str(), props);
    if (result != ERROR_SUCCESS)
    {
        _lastErrorCode = result;

        if (result == ERROR_ALREADY_EXISTS)
        {
            _lastError = L"ETW session already exists; the existing session was left untouched";
        }
        else if (result == ERROR_ACCESS_DENIED)
        {
            _lastError = L"ETW session requires administrator privileges or proper ACLs";
        }
        else
        {
            _lastError = std::format(L"Failed to start ETW session: error 0x{:08X}", static_cast<unsigned long>(result));
        }
        _sessionHandle = INVALID_PROCESSTRACE_HANDLE;
        return false;
    }
    auto rollback = wil::scope_exit([this] { Stop(); });

    // Enable the provider
    result = EnableTraceEx2(_sessionHandle,
                            &kProviderGuid,
                            EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                            TRACE_LEVEL_VERBOSE,
                            0xFFFFFFFFFFFFFFFF, // Match any keyword
                            0,                  // Match all keywords
                            enableTimeoutMs,    // Zero is asynchronous; a nonzero test budget waits for provider callbacks.
                            nullptr);

    if (result != ERROR_SUCCESS)
    {
        _lastErrorCode = result;
        _lastError     = std::format(L"Failed to enable ETW provider: error 0x{:08X}", static_cast<unsigned long>(result));
        return false;
    }

    // Open the trace for processing
    EVENT_TRACE_LOGFILE logfile{};
    logfile.LoggerName          = const_cast<wchar_t*>(_sessionName.c_str());
    logfile.ProcessTraceMode    = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    logfile.EventRecordCallback = EventRecordCallback;
    logfile.BufferCallback      = BufferCallback;
    logfile.Context             = callbackState.get();

    _traceHandle = OpenTrace(&logfile);
    if (_traceHandle == INVALID_PROCESSTRACE_HANDLE)
    {
        const ULONG errorCode = ::GetLastError();
        _lastErrorCode        = errorCode;
        _lastError            = std::format(L"Failed to open ETW trace: error 0x{:08X}", static_cast<unsigned long>(errorCode));
        return false;
    }

    if (! StartConsumerWorker(_traceHandle, callbackState, ProcessTraceConsumer, nullptr))
    {
        return false;
    }
    _callbackState = callbackState;
    rollback.release();

    return true;
}

ULONG EtwListener::ProcessTraceConsumer(void*, TRACEHANDLE traceHandle) noexcept
{
    TRACEHANDLE stableTraceHandle = traceHandle;
    return ProcessTrace(&stableTraceHandle, 1, nullptr, nullptr);
}

bool EtwListener::StartConsumerWorker(TRACEHANDLE traceHandle,
                                      const std::shared_ptr<CallbackState>& callbackState,
                                      ProcessTraceFunction processTrace,
                                      void* processTraceContext)
{
    // The worker receives the handle by value and owns the callback state. Stop can close its copy without
    // mutating ProcessTrace's local handle, and a bounded fallback cannot dangle EVENT_RECORD::UserContext.
    try
    {
#if defined(ENABLE_TESTS)
        if (std::exchange(_debugFailWorkerStart, false))
        {
            throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
        }
#endif
        _workerThread = std::jthread([traceHandle, callbackState, processTrace, processTraceContext]() noexcept
        {
            RedSalamanderMonitor::CrashReports::PrepareOwnedWorker();
            callbackState->running.store(true, std::memory_order_release);
            if (callbackState->accepting.load(std::memory_order_acquire))
            {
                const ULONG result = processTrace(processTraceContext, traceHandle);
                if (result != ERROR_SUCCESS && result != ERROR_CANCELLED && callbackState->accepting.load(std::memory_order_acquire))
                {
                    Debug::Warning(L"ProcessTrace ended with error: 0x{:08X}", static_cast<unsigned long>(result));
                }
            }
            callbackState->accepting.store(false, std::memory_order_release);
            callbackState->running.store(false, std::memory_order_release);
        });
        return true;
    }
    catch (const std::system_error&)
    {
        _lastErrorCode = ERROR_NO_SYSTEM_RESOURCES;
        _lastError     = L"Could not start the ETW consumer worker";
        return false;
    }
}

#if defined(ENABLE_TESTS)
bool EtwListener::DebugStartConsumerForTesting(TRACEHANDLE traceHandle,
                                               DebugProcessTraceFunction processTrace,
                                               DebugCloseTraceFunction closeTrace,
                                               std::shared_ptr<void> context,
                                               DWORD shutdownTimeoutMs,
                                               HANDLE* workerHandle,
                                               DebugStopSessionFunction stopSession,
                                               bool failWorkerStart)
{
    if (_workerThread.joinable() || ! processTrace || ! closeTrace || ! context || ! workerHandle || traceHandle == INVALID_PROCESSTRACE_HANDLE)
    {
        return false;
    }

    auto callbackState               = std::make_shared<CallbackState>([](const Debug::InfoParam&, const std::wstring&) {});
    callbackState->debugTraceContext = std::move(context);
    _callbackState                   = callbackState;
    _traceHandle                     = traceHandle;
    _debugCloseTrace                 = closeTrace;
    _debugStopSession                = stopSession;
    _debugFailWorkerStart            = failWorkerStart;
    _shutdownTimeoutMs               = shutdownTimeoutMs;
    auto rollback                    = wil::scope_exit([this] { Stop(); });
    if (! StartConsumerWorker(traceHandle, callbackState, processTrace, callbackState->debugTraceContext.get()))
    {
        return false;
    }
    const HANDLE process = GetCurrentProcess();
    if (! DuplicateHandle(process, _workerThread.native_handle(), process, workerHandle, SYNCHRONIZE, FALSE, 0))
    {
        return false;
    }
    rollback.release();
    return true;
}
#endif

void EtwListener::Stop()
{
    const std::shared_ptr<CallbackState> callbackState = _callbackState;
    if (callbackState)
    {
        callbackState->accepting.store(false, std::memory_order_release);
    }

    // Stop only our kernel session before closing the consumer and waiting on it.
    // This buffer has space for any name we generate and requires no shutdown allocation.
#if defined(ENABLE_TESTS)
    if (_debugStopSession)
    {
        _debugStopSession(callbackState->debugTraceContext.get());
    }
#endif
    if (_sessionHandle != INVALID_PROCESSTRACE_HANDLE)
    {
        SessionProperties session;
        const auto sessionHandle = std::exchange(_sessionHandle, INVALID_PROCESSTRACE_HANDLE);
        const ULONG result       = ControlTrace(sessionHandle, nullptr, &session.properties, EVENT_TRACE_CONTROL_STOP);
        if (result != ERROR_SUCCESS && result != ERROR_WMI_INSTANCE_NOT_FOUND)
        {
            Debug::Warning(L"ETW session stop failed: 0x{:08X}", result);
        }
    }

    // Close the consumer handle without mutating the worker-local handle passed to ProcessTrace.
    if (_traceHandle != INVALID_PROCESSTRACE_HANDLE)
    {
        const TRACEHANDLE traceHandle = _traceHandle;
        _traceHandle                  = INVALID_PROCESSTRACE_HANDLE;
#if defined(ENABLE_TESTS)
        if (_debugCloseTrace)
        {
            _debugCloseTrace(callbackState->debugTraceContext.get(), traceHandle);
        }
        else
#endif
        {
            const ULONG result = CloseTrace(traceHandle);
            if (result != ERROR_SUCCESS && result != ERROR_CTX_CLOSE_PENDING)
            {
                Debug::Warning(L"ETW consumer close failed: 0x{:08X}", result);
            }
        }
    }

    if (_workerThread.joinable())
    {
        const HANDLE workerHandle = _workerThread.native_handle();
#if defined(ENABLE_TESTS)
        const DWORD shutdownTimeoutMs = _shutdownTimeoutMs;
#else
        constexpr DWORD shutdownTimeoutMs = 5'000u;
#endif
        const DWORD waitResult = workerHandle ? WaitForSingleObject(workerHandle, shutdownTimeoutMs) : WAIT_FAILED;
        if (waitResult == WAIT_OBJECT_0)
        {
            _workerThread.join();
        }
        else
        {
            Debug::Warning(L"EtwListener::Stop: bounded wait ended with result 0x{:08X}; detaching lifetime-owned consumer state", waitResult);
            _workerThread.detach();
        }
    }

#if defined(ENABLE_TESTS)
    _debugCloseTrace   = nullptr;
    _debugStopSession  = nullptr;
    _shutdownTimeoutMs = 5'000u;
#endif
}

ULONG WINAPI EtwListener::BufferCallback(PEVENT_TRACE_LOGFILEW logfile)
{
    auto* state = logfile ? static_cast<CallbackState*>(logfile->Context) : nullptr;
    if (state && state->accepting.load(std::memory_order_acquire))
    {
        state->buffersProcessed.fetch_add(1u, std::memory_order_relaxed);
        state->eventsLost.fetch_add(logfile->EventsLost, std::memory_order_relaxed);
    }

    return state && state->accepting.load(std::memory_order_acquire) ? TRUE : FALSE;
}

VOID WINAPI EtwListener::EventRecordCallback(PEVENT_RECORD eventRecord)
{
    auto* state = eventRecord ? static_cast<CallbackState*>(eventRecord->UserContext) : nullptr;
    if (! state || ! state->accepting.load(std::memory_order_acquire))
    {
        return;
    }

    // ETW invokes this C ABI callback. Named catches prevent C++ exceptions crossing the ABI;
    // allocation failure remains fatal, while other standard failures stop this consumer once.
    try
    {
        HandleEvent(*state, eventRecord);
    }
    catch (const std::bad_alloc&)
    {
        std::terminate();
    }
    catch (const std::exception&)
    {
        state->accepting.store(false, std::memory_order_release);
        if (! state->callbackFailureLogged.exchange(true, std::memory_order_acq_rel))
        {
            Debug::Error(L"ETW event callback failed at the ABI boundary");
        }
    }
}

void EtwListener::HandleEvent(CallbackState& state, PEVENT_RECORD eventRecord)
{
    if (! eventRecord || ! state.callback || ! state.accepting.load(std::memory_order_acquire))
    {
        return;
    }

    // Verify this is from our provider
    if (memcmp(&eventRecord->EventHeader.ProviderId, &kProviderGuid, sizeof(GUID)) != 0)
    {
        return;
    }

    // Track events processed
    state.eventsProcessed.fetch_add(1u, std::memory_order_relaxed);

    // Extract event data
    Debug::InfoParam info{};
    std::wstring message;

    if (ExtractEventData(eventRecord, info, message))
    {
        state.callback(info, message);
    }
}

bool EtwListener::ExtractEventData(PEVENT_RECORD eventRecord, Debug::InfoParam& info, std::wstring& message)
{
    // PERF NOTE: TDH (Trace Data Helper) API is slow — each event requires TdhGetEventInformation
    // plus per-property TdhGetPropertySize + TdhGetProperty calls (17+ total). For a known provider
    // with a fixed schema, direct TraceLogging binary decoding would be 10-50x faster. Since the
    // RedSalamander schema (Type, Name, Detail, Message, ProcessId, ThreadId, FileTime, DurationUs,
    // Value0, Value1, Hr) is fixed at compile time, this is a viable future optimization.
    // For now, TDH overhead is acceptable because it runs on the worker thread (not the UI thread)
    // and the UI-side batch processing caps ensure responsiveness.

    // Get event information using TDH (Trace Data Helper)
    DWORD bufferSize = 0;
    ULONG result     = TdhGetEventInformation(eventRecord, 0, nullptr, nullptr, &bufferSize);

    if (result != ERROR_INSUFFICIENT_BUFFER)
    {
        return false;
    }

    std::vector<BYTE> buffer(bufferSize);
    auto* eventInfo = reinterpret_cast<PTRACE_EVENT_INFO>(buffer.data());

    result = TdhGetEventInformation(eventRecord, 0, nullptr, eventInfo, &bufferSize);
    if (result != ERROR_SUCCESS)
    {
        return false;
    }

    // Convert timestamp to FILETIME
    FILETIME ft{};
    ft.dwLowDateTime  = eventRecord->EventHeader.TimeStamp.LowPart;
    ft.dwHighDateTime = static_cast<DWORD>(eventRecord->EventHeader.TimeStamp.HighPart);

    // Initialize InfoParam
    info.time      = ft;
    info.processID = eventRecord->EventHeader.ProcessId;
    info.threadID  = eventRecord->EventHeader.ThreadId;
    info.type      = Debug::InfoParam::Type::Info; // Default, will be overwritten

    std::wstring perfScopeName;
    std::wstring perfScopeDetail;
    uint64_t perfDurationUs = 0;
    uint64_t perfValue0     = 0;
    uint64_t perfValue1     = 0;
    uint32_t perfHr         = 0;

    // Extract properties
    for (ULONG i = 0; i < eventInfo->TopLevelPropertyCount; ++i)
    {
        const EVENT_PROPERTY_INFO& propertyInfo = eventInfo->EventPropertyInfoArray[i];
        const wchar_t* propertyName             = reinterpret_cast<const wchar_t*>(reinterpret_cast<BYTE*>(eventInfo) + propertyInfo.NameOffset);

        PROPERTY_DATA_DESCRIPTOR dataDescriptor{};
        dataDescriptor.PropertyName = reinterpret_cast<ULONGLONG>(propertyName);
        dataDescriptor.ArrayIndex   = ULONG_MAX;

        DWORD propertySize = 0;
        result             = TdhGetPropertySize(eventRecord, 0, nullptr, 1, &dataDescriptor, &propertySize);
        if (result != ERROR_SUCCESS)
        {
            continue;
        }

        std::vector<BYTE> propertyBuffer(propertySize);
        result = TdhGetProperty(eventRecord, 0, nullptr, 1, &dataDescriptor, propertySize, propertyBuffer.data());
        if (result != ERROR_SUCCESS)
        {
            continue;
        }

        // Match property names from TraceLoggingWrite call
        if (_wcsicmp(propertyName, L"Type") == 0 && propertySize == sizeof(UINT32))
        {
            const UINT32 typeValue = *reinterpret_cast<UINT32*>(propertyBuffer.data());
            info.type              = static_cast<Debug::InfoParam::Type>(typeValue);
        }
        else if (_wcsicmp(propertyName, L"Name") == 0 || _wcsicmp(propertyName, L"Detail") == 0 || _wcsicmp(propertyName, L"Message") == 0)
        {
            // Counted wide string from TraceLoggingCountedWideString.
            std::wstring extracted;
            if (propertySize >= sizeof(USHORT))
            {
                const USHORT lengthInBytes = *reinterpret_cast<const USHORT*>(propertyBuffer.data());
                if (lengthInBytes > 0 && lengthInBytes <= propertySize - sizeof(USHORT))
                {
                    const wchar_t* strPtr  = reinterpret_cast<const wchar_t*>(propertyBuffer.data() + sizeof(USHORT));
                    const size_t charCount = static_cast<size_t>(lengthInBytes) / sizeof(wchar_t);
                    extracted.assign(strPtr, charCount);

                    // Trim at first NUL if present.
                    const size_t nulPos = extracted.find(L'\0');
                    if (nulPos != std::wstring::npos)
                    {
                        extracted.resize(nulPos);
                    }
                }
            }

            if (! extracted.empty())
            {
                if (_wcsicmp(propertyName, L"Message") == 0)
                {
                    message = std::move(extracted);
                }
                else if (_wcsicmp(propertyName, L"Name") == 0)
                {
                    perfScopeName = std::move(extracted);
                }
                else
                {
                    perfScopeDetail = std::move(extracted);
                }
            }
        }
        else if (_wcsicmp(propertyName, L"ProcessId") == 0 && propertySize == sizeof(UINT32))
        {
            info.processID = *reinterpret_cast<UINT32*>(propertyBuffer.data());
        }
        else if (_wcsicmp(propertyName, L"ThreadId") == 0 && propertySize == sizeof(UINT32))
        {
            info.threadID = *reinterpret_cast<UINT32*>(propertyBuffer.data());
        }
        else if (_wcsicmp(propertyName, L"FileTime") == 0 && propertySize == sizeof(UINT64))
        {
            const UINT64 fileTime    = *reinterpret_cast<UINT64*>(propertyBuffer.data());
            info.time.dwLowDateTime  = static_cast<DWORD>(fileTime & 0xFFFFFFFF);
            info.time.dwHighDateTime = static_cast<DWORD>(fileTime >> 32);
        }
        else if (_wcsicmp(propertyName, L"DurationUs") == 0 && propertySize == sizeof(UINT64))
        {
            perfDurationUs = *reinterpret_cast<const UINT64*>(propertyBuffer.data());
        }
        else if (_wcsicmp(propertyName, L"Value0") == 0 && propertySize == sizeof(UINT64))
        {
            perfValue0 = *reinterpret_cast<const UINT64*>(propertyBuffer.data());
        }
        else if (_wcsicmp(propertyName, L"Value1") == 0 && propertySize == sizeof(UINT64))
        {
            perfValue1 = *reinterpret_cast<const UINT64*>(propertyBuffer.data());
        }
        else if (_wcsicmp(propertyName, L"Hr") == 0 && propertySize == sizeof(UINT32))
        {
            perfHr = *reinterpret_cast<const UINT32*>(propertyBuffer.data());
        }
    }

    if (message.empty() && ! perfScopeName.empty())
    {
        info.type = Debug::InfoParam::Type::Perf;

        constexpr UINT64 kPerfWarningUs = 500'000;   // 500ms
        constexpr UINT64 kPerfErrorUs   = 1'000'000; // 1s

        std::wstring_view perfEmoji;
        if (perfDurationUs >= kPerfErrorUs)
        {
            perfEmoji = L"❌ ";
        }
        else if (perfDurationUs >= kPerfWarningUs)
        {
            perfEmoji = L"⚠️ ";
        }
        else
        {
            perfEmoji = L"";
        }

        const UINT64 perfDurationMs          = perfDurationUs / 1000;
        const UINT64 perfDurationUsRemainder = perfDurationUs % 1000;
        const std::wstring perfDurationText  = std::format(L"{}.{:03}ms", perfDurationMs, perfDurationUsRemainder);
        if (! perfScopeDetail.empty())
        {
            message = std::format(
                L"[perf] {}{} ({}) {} v0={} v1={} hr=0x{:08X}", perfEmoji, perfScopeName, perfScopeDetail, perfDurationText, perfValue0, perfValue1, perfHr);
        }
        else
        {
            message = std::format(L"[perf] {}{} {} v0={} v1={} hr=0x{:08X}", perfEmoji, perfScopeName, perfDurationText, perfValue0, perfValue1, perfHr);
        }
    }

    return ! message.empty();
}

EtwListener::Statistics EtwListener::GetStatistics() const
{
    const std::shared_ptr<CallbackState> state = _callbackState;
    if (! state)
    {
        return {};
    }

    const ULONG eventsProcessed = state->eventsProcessed.load(std::memory_order_relaxed);
    const ULONG eventsLost      = state->eventsLost.load(std::memory_order_relaxed);
    const ULONG totalEvents     = eventsProcessed + eventsLost;

    Statistics stats{};
    stats.buffersProcessed = state->buffersProcessed.load(std::memory_order_relaxed);
    stats.eventsProcessed  = eventsProcessed;
    stats.eventsLost       = eventsLost;
    stats.eventLossRate    = totalEvents > 0 ? (static_cast<double>(eventsLost) / static_cast<double>(totalEvents)) * 100.0 : 0.0;

    return stats;
}

bool EtwListener::IsRunning() const
{
    const std::shared_ptr<CallbackState> state = _callbackState;
    return state && state->running.load(std::memory_order_acquire);
}
