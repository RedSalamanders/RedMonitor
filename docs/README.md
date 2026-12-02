# Using RedMonitor

Launch RedMonitor.exe to receive compatible diagnostic events or open a UTF-8/UTF-16LE log. The viewer
supports severity filters, find, colored metadata, selection/copy, line numbers, auto-scroll (including
while severity filters are active), themes, always-on-top and transactional Save As. Log retention and
queued traffic are bounded with incremental oldest-first eviction and the viewer shows dropped events.

Select **File > Open Settings File** to edit RedMonitor's own profile. Saving an edit updates viewer preferences
while RedMonitor runs. RedMonitor creates a missing profile before opening it. An unreadable edit leaves the current preferences in effect. Saved window placement and
language changes apply on the next launch. On first start, RedMonitor can import viewer preferences from an
existing legacy profile and keeps the original file. [Settings locations and migration](../Specs/Core/Core_Settings.md)

Real-time ETW needs appropriate Windows session permissions. A failed session does not prevent file
viewing. Self diagnostics are opt-in with `--etw`. Printing remains unsupported.

After a crash, the next ordinary launch shows the path of the local minidump once. RedMonitor keeps
the ten most recent new dumps under "RedMonitor/Crashes" in Windows Local AppData.

After repeated graphics failure, the viewer pauses drawing and keeps the log available for export. A resize or
display change lets it try the renderer again.

Client-only applications include the public producer header and own one registration per module.
Viewer distribution is optional and separately pinned. RedPrism, RedXe and RedTilde adoption remains
tracked by the [WIP plan](../Specs/Plans/WIP/RedMonitorExtraction_2026-10-21.md).

Define the provider in exactly one translation unit of each participating EXE/DLL:

```cpp
#define REDMONITOR_DEFINE_PROVIDER
#include <RedMonitor/Client.h>

int main()
{
    RedMonitor::Provider provider;
    if (provider.Status() == ERROR_SUCCESS && provider.IsEnabled())
    {
        const ULONG status = provider.Write(RedMonitor::Severity::Info, L"RedPrism: startup complete");
        static_cast<void>(status);
    }
    // Stop owned producer threads before provider leaves scope.
}
```

Other translation units include the header without the definition macro. Pass a borrowed provider
reference only inside the same module's lifetime. Header-only clients need no DxUi or viewer library;
they link the Windows ETW import library automatically. Check IsEnabled before formatting an expensive
message. Success means accepted/disabled, not confirmed viewer delivery; oversize and invalid severity
return explicit errors. Existing dedicated performance providers remain independent.
