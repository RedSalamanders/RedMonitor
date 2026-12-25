# Crash handling

RedMonitor writes local minidumps for fatal viewer failures. The producer SDK stays independent of the viewer and never installs a process handler.

## Installation and fault handling

- On an ordinary launch, prepare the viewer's application-owned crash store under the Windows Local AppData known folder at "RedMonitor/Crashes". Refuse non-local and reparse destinations. Install before creating windows or starting workers. A failed preparation returns its error and stops startup.
- The top-level Win32 filter, unhandled worker faults, termination, invalid parameters, pure virtual calls and SIGABRT use one report writer. Prepare the completion event, stack reserve and system DbgHelp entry point while startup is healthy. The writer uses fixed storage, creates at most one dump per process failure, and does no application recovery or UI on the fault path. The process exits with the fatal status.
- A complete flushed "RedMonitor-report-*.dmp" is followed by an atomically published UTF-16 leaf name in "pending.txt". A failed report leaves any earlier pending notice intact. Reports and notices stay local.
- Help, distribution contract checks, hidden self-tests and performance captures skip the user crash store. Test builds admit the isolated "--crash-probe" and "--crash-probe-worker" commands through the owned harness. Production builds reject both commands with exit code `2` before accessing settings, mutexes, or the crash store.
- Owned listener, settings and file workers reserve the same emergency stack on entry. Test-enabled builds admit isolated viewer layout and settings watcher allocation probes through the owned harness.
- Before constructing DxUi hosts, the viewer installs protocol 2 process hooks. The synchronous reporter uses the faulting thread's saved context and the same fixed-storage dump writer. Hidden runs keep the user store disabled. DxUi terminates after reporting. Direct control construction has a failure scope that ends before ordinary message dispatch. After child hosts and work retire, the EXE retries busy shutdown while pumping UI Automation releases for up to five seconds with COM and the reporter alive. A failed drain is fatal.

## Restart

The isolated test-only `--crash-probe-dxui` invokes a contract failure through the installed hooks.
Check the fatal exit code, one complete minidump and a matching marker before testing restart.
Production launch rejects this probe with exit code `2` before accessing settings, mutexes, or the crash store.

The next ordinary launch of the viewer claims the pending notice after its main window starts. It shows a localized prompt with the report path once. On a healthy interactive start, retain the newest ten RedMonitor reports by write time and preserve legacy reports and unrelated files. RedMonitor currently creates no sidecars.

Startup guards the exact marker identity through read and retirement. A claimed unreadable or malformed marker is retired without touching its report. An inaccessible or locked marker stays in place for a later attempt. A notice requires a named ordinary report with the minidump signature.

## Validation

Run [the unattended regression](../Testing/Testing_Validation.md) with test-enabled binaries. The crash cases check each child exit status, one minidump with the MDMP signature and its matching marker per fault, the worker's actual stack reserve, overlapping faults, and marker preservation during --runtime-contract. The console store case covers retention, malformed and unreadable markers, an exact report notice, and a competing marker publisher. The visible prompt is a separate interactive validation.
