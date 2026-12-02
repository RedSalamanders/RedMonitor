#pragma once

#include "HandleIo.h"
#include "PathUtils.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef ENABLE_TESTS
#include <atomic>
#endif

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027) // WIL move-only wrappers intentionally delete copy operations.
#include <wil/resource.h>
#pragma warning(pop)

namespace Common::Files
{
enum class ExistingTargetPolicy : uint8_t
{
    FailIfExists,
    Replace,
};

struct TransactionPublishCheck
{
    void* context                     = nullptr;
    HRESULT (*verify)(void*) noexcept = nullptr;
};

#ifdef ENABLE_TESTS
namespace Testing
{
// One-shot deterministic seams for focused output-transaction fault coverage.
// They are compiled only into test-enabled binaries and never alter Release behavior.
inline std::atomic<HRESULT> g_nextWriteFailure{S_OK};
inline std::atomic<HRESULT> g_nextFlushFailure{S_OK};
inline std::atomic<HRESULT> g_nextPublishFailure{S_OK};
inline std::atomic<bool> g_nextClassicReplace{};

inline void ForceNextClassicReplaceForTest() noexcept
{
    g_nextClassicReplace.store(true, std::memory_order_relaxed);
}

inline void FailNextLocalFileTransactionWrite(HRESULT hr) noexcept
{
    g_nextWriteFailure.store(FAILED(hr) ? hr : E_FAIL, std::memory_order_relaxed);
}

inline void FailNextLocalFileTransactionFlush(HRESULT hr) noexcept
{
    g_nextFlushFailure.store(FAILED(hr) ? hr : E_FAIL, std::memory_order_relaxed);
}

inline void FailNextLocalFileTransactionPublish(HRESULT hr) noexcept
{
    g_nextPublishFailure.store(FAILED(hr) ? hr : E_FAIL, std::memory_order_relaxed);
}

[[nodiscard]] inline HRESULT TakeNextLocalFileTransactionWriteFailure() noexcept
{
    return g_nextWriteFailure.exchange(S_OK, std::memory_order_relaxed);
}

[[nodiscard]] inline HRESULT TakeNextLocalFileTransactionFlushFailure() noexcept
{
    return g_nextFlushFailure.exchange(S_OK, std::memory_order_relaxed);
}

[[nodiscard]] inline HRESULT TakeNextLocalFileTransactionPublishFailure() noexcept
{
    return g_nextPublishFailure.exchange(S_OK, std::memory_order_relaxed);
}
} // namespace Testing
#endif

// Hold every ordinary directory in the transaction path without delete sharing.
// This also keeps same-directory temporary cleanup on the directory that created it.
[[nodiscard]] inline HRESULT GuardTransactionParent(const std::filesystem::path& target, bool createParents, std::vector<wil::unique_hfile>& guards) noexcept
{
    guards.clear();
    const auto normalized   = target.lexically_normal().make_preferred();
    const std::wstring path = Common::Paths::ToExtendedWin32Path(normalized.native());
    using Common::Paths::WindowsPathClass;
    const auto kind = Common::Paths::ClassifyWindowsPath(path);
    size_t rootEnd  = 7u; // Extended drive prefix, letter and root separator.
    if (kind == WindowsPathClass::ExtendedUnc)
    {
        const size_t serverEnd = path.find(L'\\', 8u);
        if (serverEnd == std::wstring::npos || serverEnd == 8u)
            return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
        const size_t shareEnd = path.find(L'\\', serverEnd + 1u);
        if (shareEnd == std::wstring::npos || shareEnd == serverEnd + 1u)
            return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
        rootEnd = shareEnd + 1u;
    }
    else if (kind != WindowsPathClass::ExtendedDriveAbsolute)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    }
    if (rootEnd >= path.size() || path.back() == L'\\' || path.find(L':', rootEnd) != std::wstring::npos)
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);

    for (size_t end = rootEnd; end != std::wstring::npos; end = path.find(L'\\', end + 1u))
    {
        const std::wstring directory = path.substr(0, end);
        const auto open              = [&]
        {
            return CreateFileW(directory.c_str(),
                               FILE_READ_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr,
                               OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                               nullptr);
        };
        wil::unique_hfile guard(open());
        if (! guard)
        {
            const DWORD error = GetLastError();
            if (! createParents || end == rootEnd || (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND))
                return HRESULT_FROM_WIN32(error == ERROR_FILE_NOT_FOUND ? ERROR_PATH_NOT_FOUND : error);
            if (! CreateDirectoryW(directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
                return HRESULT_FROM_WIN32(GetLastError());
            guard.reset(open());
            if (! guard)
                return HRESULT_FROM_WIN32(GetLastError());
        }

        FILE_ATTRIBUTE_TAG_INFO attributes{};
        if (! GetFileInformationByHandleEx(guard.get(), FileAttributeTagInfo, &attributes, sizeof(attributes)))
            return HRESULT_FROM_WIN32(GetLastError());
        if ((attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        if ((attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
            return HRESULT_FROM_WIN32(ERROR_DIRECTORY);
        guards.push_back(std::move(guard));
    }
    return S_OK;
}

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027) // WIL member makes the transaction intentionally move-only.
// Local regular-file output transaction. It exclusively creates a unique sibling,
// accepts complete writes, flushes and optionally verifies the byte count, then
// publishes with same-volume rename/replace semantics. Abandoning or failing the
// transaction deletes only the temporary sibling and preserves the previous target.
class LocalFileTransaction final
{
public:
    LocalFileTransaction() noexcept                              = default;
    LocalFileTransaction(const LocalFileTransaction&)            = delete;
    LocalFileTransaction& operator=(const LocalFileTransaction&) = delete;

    LocalFileTransaction(LocalFileTransaction&& other) noexcept
        : _file(std::move(other._file)),
          _targetPath(std::move(other._targetPath)),
          _temporaryPath(std::move(other._temporaryPath)),
          _parents(std::move(other._parents)),
          _policy(other._policy),
          _committed(other._committed)
    {
        other._temporaryPath.clear();
        other._committed = true;
    }

    LocalFileTransaction& operator=(LocalFileTransaction&& other) noexcept
    {
        if (this != &other)
        {
            Abort();
            _file          = std::move(other._file);
            _targetPath    = std::move(other._targetPath);
            _temporaryPath = std::move(other._temporaryPath);
            _parents       = std::move(other._parents);
            _policy        = other._policy;
            _committed     = other._committed;
            other._temporaryPath.clear();
            other._committed = true;
        }
        return *this;
    }

    ~LocalFileTransaction() noexcept
    {
        Abort();
    }

    [[nodiscard]] static HRESULT Create(const std::filesystem::path& targetPath,
                                        ExistingTargetPolicy policy,
                                        bool createParentDirectories,
                                        LocalFileTransaction& out) noexcept
    {
        out.Abort();
        if (targetPath.empty())
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
        }

        std::error_code ec;
        std::filesystem::path normalizedTarget = std::filesystem::absolute(targetPath, ec).lexically_normal();
        if (ec || normalizedTarget.empty() || normalizedTarget.parent_path().empty())
        {
            return ec ? HRESULT_FROM_WIN32(static_cast<DWORD>(ec.value())) : HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
        }

        const std::filesystem::path extendedTarget(Common::Paths::ToExtendedWin32Path(normalizedTarget.native()));
        std::vector<wil::unique_hfile> parents;
        const HRESULT parentStatus = GuardTransactionParent(normalizedTarget, createParentDirectories, parents);
        if (FAILED(parentStatus))
            return parentStatus;

        const DWORD targetAttributes = GetFileAttributesW(extendedTarget.c_str());
        if (targetAttributes != INVALID_FILE_ATTRIBUTES)
        {
            if ((targetAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0)
                return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
            if (policy == ExistingTargetPolicy::FailIfExists)
                return HRESULT_FROM_WIN32(ERROR_FILE_EXISTS);
        }
        else
        {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
            {
                return HRESULT_FROM_WIN32(error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error);
            }
        }

        Common::Paths::UniqueSiblingFileOptions options{};
        options.prefix             = L".$rs-transaction-";
        options.suffix             = L".tmp";
        options.desiredAccess      = GENERIC_WRITE | DELETE;
        options.shareMode          = FILE_SHARE_READ;
        options.flagsAndAttributes = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN;

        std::wstring temporaryPath;
        wil::unique_hfile file;
        const HRESULT createHr = Common::Paths::CreateUniqueSiblingFile(extendedTarget.native(), options, temporaryPath, file);
        if (FAILED(createHr))
        {
            return createHr;
        }

        out._file          = std::move(file);
        out._targetPath    = extendedTarget;
        out._temporaryPath = std::filesystem::path(std::move(temporaryPath));
        out._parents       = std::move(parents);
        out._policy        = policy;
        out._committed     = false;
        return S_OK;
    }

    [[nodiscard]] HRESULT Write(std::span<const std::byte> bytes) noexcept
    {
#ifdef ENABLE_TESTS
        const HRESULT injectedFailure = Testing::TakeNextLocalFileTransactionWriteFailure();
        if (FAILED(injectedFailure))
        {
            return injectedFailure;
        }
#endif
        return Common::HandleIo::WriteAll(_file.get(), bytes);
    }

    [[nodiscard]] HRESULT Write(const void* data, size_t byteCount) noexcept
    {
#ifdef ENABLE_TESTS
        const HRESULT injectedFailure = Testing::TakeNextLocalFileTransactionWriteFailure();
        if (FAILED(injectedFailure))
        {
            return injectedFailure;
        }
#endif
        return Common::HandleIo::WriteAll(_file.get(), data, byteCount);
    }

    [[nodiscard]] HRESULT Write(std::string_view bytes) noexcept
    {
        return Write(bytes.data(), bytes.size());
    }

    [[nodiscard]] HRESULT Commit(std::optional<uint64_t> expectedSize                 = std::nullopt,
                                 BY_HANDLE_FILE_INFORMATION* committedFileInformation = nullptr,
                                 TransactionPublishCheck check                        = {}) noexcept
    {
        if (! _file || _temporaryPath.empty() || _targetPath.empty() || _committed)
        {
            return E_UNEXPECTED;
        }

        if (expectedSize.has_value())
        {
            LARGE_INTEGER actualSize{};
            if (GetFileSizeEx(_file.get(), &actualSize) == FALSE)
            {
                const DWORD error = GetLastError();
                return HRESULT_FROM_WIN32(error == ERROR_SUCCESS ? ERROR_READ_FAULT : error);
            }
            if (actualSize.QuadPart < 0 || static_cast<uint64_t>(actualSize.QuadPart) != expectedSize.value())
            {
                return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            }
        }

#ifdef ENABLE_TESTS
        const HRESULT injectedFlushFailure = Testing::TakeNextLocalFileTransactionFlushFailure();
        if (FAILED(injectedFlushFailure))
        {
            return injectedFlushFailure;
        }
#endif
        if (FlushFileBuffers(_file.get()) == FALSE)
        {
            const DWORD error = GetLastError();
            return HRESULT_FROM_WIN32(error == ERROR_SUCCESS ? ERROR_WRITE_FAULT : error);
        }
        BY_HANDLE_FILE_INFORMATION finalizedInformation{};
        if (committedFileInformation)
        {
            if (GetFileInformationByHandle(_file.get(), &finalizedInformation) == FALSE)
            {
                const DWORD error = GetLastError();
                return HRESULT_FROM_WIN32(error == ERROR_SUCCESS ? ERROR_READ_FAULT : error);
            }
        }

#ifdef ENABLE_TESTS
        const HRESULT injectedPublishFailure = Testing::TakeNextLocalFileTransactionPublishFailure();
        if (FAILED(injectedPublishFailure))
        {
            return injectedPublishFailure;
        }
#endif
        DWORD handleRenameError = ERROR_SUCCESS;
        if (_policy == ExistingTargetPolicy::Replace)
        {
            bool forceClassic = false;
#ifdef ENABLE_TESTS
            forceClassic = Testing::g_nextClassicReplace.exchange(false, std::memory_order_relaxed);
#endif
            const std::wstring& targetNative = _targetPath.native();
            if (targetNative.size() > (std::numeric_limits<size_t>::max)() / sizeof(wchar_t))
            {
                return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
            }
            const size_t fileNameBytes    = targetNative.size() * sizeof(wchar_t);
            constexpr size_t kHeaderBytes = offsetof(FILE_RENAME_INFO, FileName);
            if (fileNameBytes > (std::numeric_limits<DWORD>::max)() - kHeaderBytes - sizeof(wchar_t) ||
                fileNameBytes > (std::numeric_limits<size_t>::max)() - kHeaderBytes - sizeof(wchar_t))
            {
                return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
            }
            std::vector<std::byte> renameStorage(kHeaderBytes + fileNameBytes + sizeof(wchar_t));
            auto* const rename     = reinterpret_cast<FILE_RENAME_INFO*>(renameStorage.data());
            rename->Flags          = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
            rename->RootDirectory  = nullptr;
            rename->FileNameLength = static_cast<DWORD>(fileNameBytes);
            std::memcpy(rename->FileName, targetNative.data(), fileNameBytes);
            if (check.verify)
            {
                const HRESULT verified = check.verify(check.context);
                if (FAILED(verified))
                    return verified;
            }
            if (! forceClassic && SetFileInformationByHandle(_file.get(), FileRenameInfoEx, rename, static_cast<DWORD>(renameStorage.size())) != FALSE)
            {
                _file.reset();
                _temporaryPath.clear();
                _committed = true;
                if (committedFileInformation)
                {
                    *committedFileInformation = finalizedInformation;
                }
                return S_OK;
            }
            handleRenameError = forceClassic ? ERROR_NOT_SUPPORTED : GetLastError();
            if (handleRenameError != ERROR_INVALID_PARAMETER && handleRenameError != ERROR_INVALID_FUNCTION && handleRenameError != ERROR_NOT_SUPPORTED &&
                handleRenameError != ERROR_CALL_NOT_IMPLEMENTED && handleRenameError != ERROR_ACCESS_DENIED)
            {
                return HRESULT_FROM_WIN32(handleRenameError == ERROR_SUCCESS ? ERROR_WRITE_FAULT : handleRenameError);
            }
        }

        _file.reset();
        if (check.verify)
        {
            const HRESULT verified = check.verify(check.context);
            if (FAILED(verified))
                return verified;
        }
        const DWORD moveFlags = MOVEFILE_WRITE_THROUGH | (_policy == ExistingTargetPolicy::Replace ? static_cast<DWORD>(MOVEFILE_REPLACE_EXISTING) : 0u);
        const BOOL published  = check.verify && _policy == ExistingTargetPolicy::Replace
                                    ? ReplaceFileW(_targetPath.c_str(), _temporaryPath.c_str(), nullptr, 0, nullptr, nullptr)
                                    : MoveFileExW(_temporaryPath.c_str(), _targetPath.c_str(), moveFlags);
        if (published == FALSE)
        {
            const DWORD error = GetLastError();
            return HRESULT_FROM_WIN32(error != ERROR_SUCCESS ? error : (handleRenameError != ERROR_SUCCESS ? handleRenameError : ERROR_WRITE_FAULT));
        }

        _temporaryPath.clear();
        _committed = true;
        if (committedFileInformation)
        {
            *committedFileInformation = finalizedInformation;
        }
        return S_OK;
    }

    [[nodiscard]] HANDLE GetHandle() const noexcept
    {
        return _file.get();
    }

    [[nodiscard]] const std::filesystem::path& TargetPath() const noexcept
    {
        return _targetPath;
    }

    void Abort() noexcept
    {
        _file.reset();
        if (! _committed && ! _temporaryPath.empty())
        {
            static_cast<void>(DeleteFileW(_temporaryPath.c_str()));
        }
        _temporaryPath.clear();
        _targetPath.clear();
        _parents.clear();
        _committed = false;
    }

private:
    wil::unique_hfile _file;
    std::filesystem::path _targetPath;
    std::filesystem::path _temporaryPath;
    std::vector<wil::unique_hfile> _parents;
    ExistingTargetPolicy _policy = ExistingTargetPolicy::FailIfExists;
    bool _committed              = false;
};
#pragma warning(pop)
} // namespace Common::Files
