#define REDSAL_DEFINE_TRACE_PROVIDER
#include "Helpers.h"
#include "PathUtils.h"
#include "SettingsStore.h"
#include "SettingsWatcher.h"
#include "TestSupport.Tests.Runner.h"
#include "TestSupport/TestSupport.Tests.FailureReports.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>

namespace
{
[[nodiscard]] bool TakeSettingsChange(HWND window, DWORD timeout) noexcept
{
    const ULONGLONG deadline = GetTickCount64() + timeout;
    for (;;)
    {
        MSG message{};
        if (PeekMessageW(&message, window, SettingsWatcher::ChangedMessage, SettingsWatcher::ChangedMessage, PM_REMOVE))
        {
            return true;
        }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline ||
            MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(deadline - now), QS_POSTMESSAGE, MWMO_INPUTAVAILABLE) != WAIT_OBJECT_0)
        {
            return false;
        }
    }
}

[[nodiscard]] bool CheckSettingsWatcher()
{
    std::error_code error;
    const auto fixture = RedSalamander::TestSupport::AcquireTestDirectory({L"SettingsTests", L"watcher", L"watch"}, error);
    if (error || fixture.empty())
    {
        std::fputs("Settings watcher requires an authorized fixture directory.\n", stderr);
        return false;
    }

    const wil::unique_hwnd receiver(CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr));
    const auto directory = fixture / L"Monitor" / L"Settings";
    const auto file      = directory / L"fixture.settings.json";
    wil::unique_event examined;
    examined.create();
    SettingsWatcher watcher;
    watcher.DebugSetExaminedEvent(examined.get());
    if (! receiver || FAILED(watcher.Start(receiver.get(), file)) || ! TakeSettingsChange(receiver.get(), 5000) ||
        WaitForSingleObject(examined.get(), 5'000u) != WAIT_OBJECT_0)
    {
        std::fputs("Settings watcher did not post its startup notification.\n", stderr);
        return false;
    }
    watcher.Acknowledge();
    if (! std::filesystem::create_directories(directory, error) || error)
    {
        std::fputs("Settings watcher missed the creation of its settings directory.\n", stderr);
        return false;
    }
    const auto write = [](const std::filesystem::path& path, std::string_view text)
    {
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream << text;
        stream.close();
        return stream.good();
    };
    if (! write(file, "{}") || ! TakeSettingsChange(receiver.get(), 5000))
    {
        std::fputs("Settings watcher missed a file created in its settings directory.\n", stderr);
        return false;
    }
    watcher.Acknowledge();
    examined.ResetEvent();
    if (! write(directory / L"unrelated.txt", "no profile change") || WaitForSingleObject(examined.get(), 5'000u) != WAIT_OBJECT_0 ||
        TakeSettingsChange(receiver.get(), 0) || FAILED(watcher.Status()))
    {
        std::fputs("An unrelated directory notification must not wake the settings UI.\n", stderr);
        return false;
    }
    if (! write(file, "{\"viewer\":true}") || ! TakeSettingsChange(receiver.get(), 5000))
        return false;
    watcher.Acknowledge();
    watcher.Stop();
    (void)TakeSettingsChange(receiver.get(), 0);
    if (! write(file, "{}") || TakeSettingsChange(receiver.get(), 0))
    {
        std::fputs("Settings watcher did not stop before its receiver was destroyed.\n", stderr);
        return false;
    }

    std::puts("PASS: settings watcher follows missing ancestors, filters an observed unrelated wake, reports profile changes and joins on stop");
    return true;
}

[[nodiscard]] bool CheckColdSettingsRecovery()
{
    constexpr wchar_t rootVariable[] = L"REDMONITOR_TEST_ROOT";
    constexpr auto appId             = Common::Settings::kMonitorSettingsAppId;
    wchar_t rootText[32768]{};
    const DWORD rootLength = GetEnvironmentVariableW(rootVariable, rootText, static_cast<DWORD>(std::size(rootText)));
    if (rootLength == 0 || rootLength >= std::size(rootText))
    {
        std::fputs("Cold settings recovery requires an owned run directory.\n", stderr);
        return false;
    }

    const auto restoreRoot = wil::scope_exit([&] { SetEnvironmentVariableW(rootVariable, rootText); });
    using namespace Common::Settings;
    if (! SetEnvironmentVariableW(rootVariable, L"relative-settings-test-root") || ! GetSettingsPath(appId).empty() ||
        ! SetEnvironmentVariableW(rootVariable, rootText))
    {
        std::fputs("An invalid settings test root must fail closed.\n", stderr);
        return false;
    }

    const auto profile        = GetSettingsPath(appId);
    const auto scratch        = std::filesystem::path(rootText).lexically_normal() / L"settings-store";
    const auto ownedDirectory = scratch / L"RedMonitor" / L"Settings";
    if (profile.empty() || ! Common::Testing::TestSandboxPathEquals(profile.parent_path(), ownedDirectory))
    {
        std::fputs("Settings were not redirected to the owned run directory.\n", stderr);
        return false;
    }
    const std::filesystem::path extendedDirectory(Common::Paths::ToExtendedWin32Path(ownedDirectory.native()));
    const std::filesystem::path extendedProfile(Common::Paths::ToExtendedWin32Path(profile.native()));
    std::error_code error;
    if (! std::filesystem::create_directories(extendedDirectory, error))
    {
        std::fputs("Cold settings recovery needs a fresh fixture directory.\n", stderr);
        return false;
    }

    const auto writeFile = [](const std::filesystem::path& path, std::string_view text)
    {
        const std::filesystem::path extended(Common::Paths::ToExtendedWin32Path(path.native()));
        std::ofstream stream(extended, std::ios::binary | std::ios::trunc);
        stream << text;
        stream.close();
        return stream.good();
    };
    const auto write = [&](std::string_view text) { return writeFile(profile, text); };
    const auto read  = [](const std::filesystem::path& path)
    {
        const std::filesystem::path extended(Common::Paths::ToExtendedWin32Path(path.native()));
        std::ifstream stream(extended, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };

    const auto legacyDirectory = scratch / L"RedSalamander" / L"Settings";
    const auto legacy          = legacyDirectory / L"RedSalamanderMonitor-7.0.settings.json";
    const std::filesystem::path extendedLegacy(Common::Paths::ToExtendedWin32Path(legacy.native()));
    constexpr std::string_view legacyBytes = R"({"schemaVersion":16,"monitor":{"menu":{"showIds":false}},
        "ui":{"language":"fr-FR","confirmRecycle":true},"plugins":{"legacyProbe":123},"futureLegacy":"unrelated"})";
    if (! std::filesystem::create_directories(extendedLegacy.parent_path(), error) || ! writeFile(legacy, legacyBytes))
    {
        std::fputs("Could not prepare the isolated legacy profile.\n", stderr);
        return false;
    }

    const DWORD legacyAttributes = GetFileAttributesW(extendedLegacy.c_str());
    if (legacyAttributes == INVALID_FILE_ATTRIBUTES ||
        ! SetFileAttributesW(extendedLegacy.c_str(), (legacyAttributes & ~FILE_ATTRIBUTE_NORMAL) | FILE_ATTRIBUTE_READONLY))
    {
        std::fputs("Could not make the legacy migration input read-only.\n", stderr);
        return false;
    }
    auto restoreLegacyAttributes = wil::scope_exit([&] { SetFileAttributesW(extendedLegacy.c_str(), legacyAttributes); });

    Settings imported;
    if (TryLoadSettingsNoRecovery(appId, imported) != S_FALSE || LoadSettingsWithRecoveryInfo(appId, imported, nullptr) != S_OK || ! imported.monitor ||
        imported.monitor->menu.showIds || imported.persistence.expectedFileStamp.has_value())
    {
        std::fputs("Cold import must read viewer data and expect a vacant destination.\n", stderr);
        return false;
    }
    constexpr std::string_view winner = R"({"schemaVersion":16,"monitor":{"menu":{"showIds":true}},"futureViewer":"keep"})";
    if (! write(winner) || SaveSettings(appId, imported) != HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH) || read(profile) != winner)
    {
        std::fputs("Migration must preserve a competing canonical creation.\n", stderr);
        return false;
    }
    Settings current;
    if (LoadSettings(appId, current) != S_OK || ! current.monitor || ! current.monitor->menu.showIds)
        return false;
    // Foreign typed fields are outside the monitor schema even if a private caller populated them.
    current.windows.emplace(std::wstring(1, static_cast<wchar_t>(0xD800)), WindowPlacement{});
    current.plugins.currentFileSystemPluginId.assign(1, static_cast<wchar_t>(0xD800));
    if (SaveSettings(appId, current) != S_OK || read(profile).find("futureViewer") == std::string::npos)
    {
        std::fputs("Canonical settings must win and round-trip their unknown root members.\n", stderr);
        return false;
    }
    if (! std::filesystem::remove(extendedProfile, error) || LoadSettings(appId, imported) != S_OK || ! imported.monitor || imported.monitor->menu.showIds ||
        ! imported.ui || imported.ui->language != L"fr-FR" || read(legacy) != legacyBytes)
    {
        std::fputs("A successful cold import must retain the read-only legacy bytes.\n", stderr);
        return false;
    }
    const auto migrated = read(profile);
    if (migrated.find("showIds") == std::string::npos || migrated.find("fr-FR") == std::string::npos || migrated.find("legacyProbe") != std::string::npos ||
        migrated.find("futureLegacy") != std::string::npos || migrated.find("confirmRecycle") != std::string::npos)
    {
        std::fputs("The new profile must contain only the imported viewer settings.\n", stderr);
        return false;
    }
    if (! SetFileAttributesW(extendedLegacy.c_str(), legacyAttributes))
    {
        return false;
    }
    restoreLegacyAttributes.release();
    const auto fallbackLegacy = legacyDirectory / L"RedSalamanderMonitor.settings.json";
    const std::filesystem::path extendedFallback(Common::Paths::ToExtendedWin32Path(fallbackLegacy.native()));
    if (! std::filesystem::remove(extendedProfile, error) || ! writeFile(legacy, "{ bad first") || ! writeFile(fallbackLegacy, legacyBytes) ||
        LoadSettings(appId, imported) != S_OK || ! imported.monitor || imported.monitor->menu.showIds || read(legacy) != "{ bad first" ||
        read(fallbackLegacy) != legacyBytes || ! std::filesystem::remove(extendedFallback, error))
    {
        std::fputs("An unusable first profile must not prevent a later compatible import.\n", stderr);
        return false;
    }
    if (! std::filesystem::remove(extendedProfile, error) || ! writeFile(legacy, "{ bad legacy") || LoadSettings(appId, imported) != S_FALSE ||
        TryLoadSettingsNoRecovery(appId, current) != S_OK || read(legacy) != "{ bad legacy")
    {
        std::fputs("A malformed legacy file must stay in place while the new profile receives readable defaults.\n", stderr);
        return false;
    }
    const auto legacyMain = legacyDirectory / L"RedSalamander-7.0.settings.json";
    const std::filesystem::path extendedMain(Common::Paths::ToExtendedWin32Path(legacyMain.native()));
    if (! std::filesystem::remove(extendedLegacy, error) || ! std::filesystem::remove(extendedProfile, error) || ! writeFile(legacyMain, legacyBytes) ||
        LoadSettings(appId, imported) != S_OK || ! imported.monitor || imported.monitor->menu.showIds || imported.ui ||
        read(profile).find("fr-FR") != std::string::npos || read(legacyMain) != legacyBytes)
    {
        std::fputs("Import from the former main profile must keep only the historical Monitor section.\n", stderr);
        return false;
    }
    if (! std::filesystem::remove(extendedMain, error) || ! std::filesystem::remove(extendedProfile, error) || LoadSettings(appId, imported) != S_FALSE ||
        TryLoadSettingsNoRecovery(appId, current) != S_OK)
    {
        std::fputs("A first run without any profile must create readable viewer defaults.\n", stderr);
        return false;
    }

    if (! std::filesystem::remove(extendedProfile, error))
        return false;
    auto lockPath = extendedProfile;
    lockPath += L".lock";
    wil::unique_hfile writer(
        CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    OVERLAPPED range{};
    using DirectoryWatch     = wil::unique_any<HANDLE, decltype(&FindCloseChangeNotification), FindCloseChangeNotification>;
    const HANDLE watchHandle = FindFirstChangeNotificationW(extendedDirectory.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME);
    DirectoryWatch staged(watchHandle == INVALID_HANDLE_VALUE ? nullptr : watchHandle);
    if (! writer || ! staged || ! LockFileEx(writer.get(), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &range))
        return false;

    Settings firstStart;
    HRESULT firstResult = E_FAIL;
    std::jthread start([&] { firstResult = LoadSettings(appId, firstStart); });
    auto releaseWriter = wil::scope_exit([&] { writer.reset(); });
    if (WaitForSingleObject(staged.get(), 5'000u) != WAIT_OBJECT_0 || std::filesystem::exists(extendedProfile) || ! write(winner))
        return false;
    writer.reset();
    start.join();
    if (firstResult != S_OK || ! firstStart.persistence.expectedFileStamp || ! firstStart.monitor || ! firstStart.monitor->menu.showIds ||
        read(profile) != winner)
    {
        std::fputs("A first start waiting for commit admission must reload the canonical winner.\n", stderr);
        return false;
    }

    bool created = true;
    std::filesystem::path editorPath;
    Settings editorSnapshot;
    if (MaterializeMonitorSettingsFile(editorSnapshot, editorPath, created) != S_OK || created || editorPath != profile || read(profile) != winner ||
        ! std::filesystem::remove(extendedProfile, error) || MaterializeMonitorSettingsFile(editorSnapshot, editorPath, created) != S_OK || ! created ||
        ! editorSnapshot.persistence.expectedFileStamp || TryLoadSettingsNoRecovery(appId, current) != S_OK)
    {
        std::fputs("Opening settings must preserve an existing profile and materialize an absent one.\n", stderr);
        return false;
    }

    const auto protectedProfile = ownedDirectory / L"protected-settings.json";
    if (! writeFile(protectedProfile, winner) || ! std::filesystem::remove(extendedProfile, error))
        return false;
    if (RedSalamander::TestSupport::CreateFixtureSymbolicLink(scratch, profile, protectedProfile, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE, error))
    {
        auto removeLink                = wil::scope_exit([&] { DeleteFileW(extendedProfile.c_str()); });
        constexpr HRESULT kRefusedLink = HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        if (MaterializeMonitorSettingsFile(editorSnapshot, editorPath, created) != kRefusedLink || created ||
            TryLoadSettingsNoRecovery(appId, current) != kRefusedLink || SaveSettings(appId, editorSnapshot) != kRefusedLink ||
            read(protectedProfile) != winner)
            return false;
        std::puts("PASS: settings refuses a reparse target and preserves its original bytes");
    }
    else if (error.category() != std::system_category() || error.value() != ERROR_PRIVILEGE_NOT_HELD)
    {
        return false;
    }
    else
    {
        std::puts("SKIP: settings symlink fixture requires the local Windows privilege");
    }

    constexpr std::string_view malformed{"{ incomplete"};
    Settings settings;
    if (! write(malformed) || LoadSettings(appId, settings) != S_FALSE || TryLoadSettingsNoRecovery(appId, settings) != S_OK)
    {
        std::fputs("Malformed settings must be backed up before a readable template is installed.\n", stderr);
        return false;
    }

    const auto backupPrefix = profile.filename().native() + L".bad.";
    const auto backupCount  = [&](bool requireMalformedBytes)
    {
        size_t count = 0;
        for (const auto& entry : std::filesystem::directory_iterator(extendedDirectory))
        {
            if (entry.path().filename().native().starts_with(backupPrefix) && (! requireMalformedBytes || read(entry.path()) == malformed))
            {
                ++count;
            }
        }
        return count;
    };
    if (backupCount(false) != 1u || backupCount(true) != 1u)
    {
        std::fputs("The recovery backup must hold the exact malformed bytes.\n", stderr);
        return false;
    }

    for (const auto incompatible : {std::string_view{R"(["foreign settings"])"}, std::string_view{R"({"schemaVersion":999,"source":"foreign"})"}})
    {
        if (! write(incompatible) || LoadSettings(appId, settings) != S_FALSE || SaveSettings(appId, settings) == S_OK || read(profile) != incompatible ||
            backupCount(false) != 1u)
        {
            std::fputs("Readable incompatible settings must stay in place and refuse automatic save.\n", stderr);
            return false;
        }
    }

    std::puts("PASS: cold settings recovery stays in the owned run directory, backs up malformed bytes, and preserves readable incompatible profiles");
    return true;
}
} // namespace

int main(int argc, char** argv)
{
    RedSalamander::TestSupport::RouteFailureReportsAwayFromDialogs();
    if (argc == 2 && std::strcmp(argv[1], "--failure-report-self-test") == 0)
        return RedSalamander::TestSupport::RunFailureReportRoutingSelfTest();
    if (argc == 2 && std::strcmp(argv[1], "--settings-watch-self-test") == 0)
        return CheckSettingsWatcher() ? 0 : 1;
    if (argc == 2 && std::strcmp(argv[1], "--settings-cold-recovery-self-test") == 0)
        return CheckColdSettingsRecovery() ? 0 : 1;
    const auto path = Common::Settings::GetSettingsPath(Common::Settings::kMonitorSettingsAppId);
#if defined(_DEBUG)
    constexpr auto expected = L"RedMonitor-debug.settings.json";
#else
    constexpr auto expected = L"RedMonitor.settings.json";
#endif
    if (path.filename() != expected || path.parent_path().filename() != L"Settings" || path.parent_path().parent_path().filename() != L"RedMonitor")
    {
        std::fputs("Expected the independent RedMonitor settings path.\n", stderr);
        return 1;
    }
    std::puts("PASS: settings path is independent of RedSalamander and the RedMonitor product version");
    return 0;
}
