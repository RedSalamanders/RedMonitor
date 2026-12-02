#pragma once

#include "Common.Tests.SandboxPath.h"
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <windows.h>

// The imported tests need only a fresh per-case directory, not RedSalamander's drive-root sandbox.
// test.ps1 supplies a unique, repository-local root. Never clean or follow an existing directory.
namespace RedSalamander::TestSupport
{
struct TestDirectoryOptions
{
    std::wstring_view harnessSegment;
    std::wstring_view leafSegment;
    std::wstring_view fallbackRunIdPrefix;
};

inline std::filesystem::path AcquireTestDirectory(const TestDirectoryOptions& options, std::error_code& error)
{
    wchar_t buffer[32768]{};
    const DWORD length = GetEnvironmentVariableW(L"REDMONITOR_TEST_ROOT", buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0)
    {
        const DWORD legacyLength               = GetEnvironmentVariableW(L"REDSALAMANDER_TEST_ROOT", buffer, static_cast<DWORD>(std::size(buffer)));
        const std::filesystem::path repository = Common::Testing::FindTestRepositoryRoot(error);
        if (legacyLength == 0 || legacyLength >= std::size(buffer) || error ||
            ! Common::Testing::IsAuthorizedTestSandboxPath(std::filesystem::path(buffer), repository, false, error))
        {
            error = std::make_error_code(std::errc::permission_denied);
            return {};
        }
    }
    if (length >= std::size(buffer))
    {
        error = std::make_error_code(std::errc::invalid_argument);
        return {};
    }
    std::filesystem::path root = std::filesystem::path(buffer).lexically_normal();
    if (length == 0)
    {
        wchar_t runId[161]{};
        const DWORD runLength = GetEnvironmentVariableW(L"REDSALAMANDER_TEST_RUN_ID", runId, static_cast<DWORD>(std::size(runId)));
        const std::wstring_view run(runId);
        if (runLength == 0 || runLength >= std::size(runId) || run == L"." || run == L".." ||
            run.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != std::wstring_view::npos)
        {
            error = std::make_error_code(std::errc::permission_denied);
            return {};
        }
        root /= std::filesystem::path(L"runs") / run / L"scratch" / L"redmonitor";
    }
    else if (! Common::Testing::IsAuthorizedLocalTestSandboxPath(root, error))
    {
        return {};
    }
    for (const auto segment : {options.harnessSegment, options.leafSegment})
    {
        if (segment.empty() || segment.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::wstring_view::npos)
        {
            error = std::make_error_code(std::errc::invalid_argument);
            return {};
        }
    }
    const std::filesystem::path destination = root / options.harnessSegment / options.leafSegment;
    for (auto current = destination; ! current.empty(); current = current.parent_path())
    {
        const DWORD attributes = GetFileAttributesW(current.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        {
            error = std::make_error_code(std::errc::permission_denied);
            return {};
        }
        if (current == current.parent_path())
        {
            break;
        }
    }
    if (! std::filesystem::create_directories(destination, error))
    {
        if (! error)
        {
            error = std::make_error_code(std::errc::file_exists);
        }
        return {};
    }
    return destination;
}

[[nodiscard]] inline bool CreateFixtureSymbolicLink(
    const std::filesystem::path& run, const std::filesystem::path& link, const std::filesystem::path& target, DWORD flags, std::error_code& error) noexcept
{
    using namespace Common::Testing;
    if (! IsSameOrDescendantTestSandboxPath(link, run) || ! IsSameOrDescendantTestSandboxPath(target, run) || TestSandboxPathEquals(link, run) ||
        TestSandboxPathEquals(target, run))
    {
        error = std::make_error_code(std::errc::permission_denied);
        return false;
    }
    if (! IsAuthorizedLocalTestSandboxPath(link, error) || ! IsAuthorizedLocalTestSandboxPath(target, error))
        return CreateSandboxedSymbolicLink(link, target, flags, error);

    if (! CreateSymbolicLinkW(link.c_str(), target.c_str(), flags))
    {
        error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
        return false;
    }
    return true;
}
} // namespace RedSalamander::TestSupport
