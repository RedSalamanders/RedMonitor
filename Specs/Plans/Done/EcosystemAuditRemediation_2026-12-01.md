# RedMonitor ecosystem audit remediation

**DONE · 2 December 2026 · planned 1 December 2026 at `279c8bac`**

The native x64 and ARM64 Release pass at `d20440f` covers the admitted Regression suite. It includes the guarded classic-replacement tests. LiveEtw and ContainedInstallation carry their own acceptance. The audit prioritized **RM-02** and the **RM-03** production-callback boundary.

The implementation preserved the versioned single-header producer contract. The extraction queue owns the remaining settings closure and its consumer cutover. [Extraction and adoption](../WIP/RedMonitorExtraction_2026-10-21.md) · [State machines](../WIP/ExplicitStateMachines_2026-11-10.md) · [Convergence](../WIP/CodeConventionsConvergence_2026-11-19.md) · [Release run](https://github.com/RedSalamanders/RedMonitor/actions/runs/46263286864)

The audit implementation starts from published `ce71013`. The shared engine policies were integrated by RedMonitor
#196 at `f45de624`, with engine `deca88d3`. That revision passed x64 and ARM64 Regression and executed production
smoke. The viewer, file, settings, crash, SDK, and installer changes qualified separately.
[Receiving PR](https://github.com/RedSalamanders/RedMonitor/pull/196) · [Receiving qualification](https://github.com/RedSalamanders/RedMonitor/actions/runs/46857145406)

## 1. Rendering and producer lifetime

### RM-02 Make view construction and graphics failure bounded

- [x] At all three `LayoutPacket` allocation sites, choose the established allocation outcome before dereferencing. Keep the sequence and diagnostic state coherent if a packet cannot be published. Check `CreateTextFormat` and brush acquisition before drawing. Publish a complete device resource set or roll it back to a known empty state.
- [x] Check the `noexcept` width-worker allocation and vector growth paths against the host allocation contract. A failed layout or graphics resource must not cause an endless invalidate/repaint cycle. Distinguish a known device loss from an ordinary frame failure, and use the owning recovery budget and final state. A fallback renderer requires a witnessed recovery path.
- Verify injected allocation, format and brush failures, one transient EndDraw or Present failure, and persistent draw failure. Assert view validity, restored output when applicable, retry bounds, and a blocked idle loop after terminal failure. Use independent frame/wake counters when reporting sustained CPU or GPU use. [Layout allocation](../../../src/ColorTextView.cpp#L3623) · [Present path](../../../src/ColorTextView.cpp#L3084) · [Performance contract](../../Core/Core_PerformanceAndResources.md)

### RM-03 Detach only state the callback can safely own

- [x] Replace the production callback's borrowed global view access with an owned endpoint whose delivery admission can be revoked while an admitted callback is still executing. Keep a safe destination or an explicit drop outcome until the last in-flight callback returns. Ensure worker construction does not publish `running` before ownership of handles and startup is settled.
- [x] Reconcile reject, session stop, handle close, and bounded wait with the real-time ETW contract. Preserve the existing listener-state detach test. Verify an already admitted production delivery paused across view teardown, failed worker construction, and ordered stop with queued events. Assert that no callback attempts to post through a retired destination.
- A real-time `CloseTrace` call can precede `ProcessTrace` returning. The test pauses the production delivery after admission, revokes the destination and checks that the late callback drops its event. [Listener shutdown](../../../src/EtwListener.cpp#L256) · [Production callback](../../../src/RedMonitor.cpp#L4949) · [Transport contract](../../Core/Core_Transport.md) · [CloseTrace](https://learn.microsoft.com/en-us/windows/win32/api/evntrace/nf-evntrace-closetrace)

## 2. File, settings, and crash behavior

### RM-01 Preserve the tested classic replacement guard

The unconditional self-conflict allegation is closed. `ReplaceFileW` opens the replaced file for read/delete, and the forced classic exporter and live-guard cases passed in hosted Release. Keep the no-write guard throughout the covered commit. [Exporter test](../../../Tests/MonitorTests/Monitor.Tests.Runner.cpp#L1078) · [Live guard test](../../../Tests/MonitorTests/Monitor.Tests.Runner.cpp#L1230) · [ReplaceFileW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-replacefilew)

- [x] Establish the supported reparse-target and parent policy for settings and export. Exercise refusal and any claimed filesystem/provider fallback with an owned target, a concurrent writer, and either a verified publication or an unchanged original. Reopen the classic bug only for a provider that reproduces it. [Transaction](../../../support/LocalFileTransaction.h#L91) · [Settings write guard](../../../support/SettingsStore.cpp#L6696)

### RM-04 Report cancellation using the operation's terminal state

- [x] Map a lower-level abort to the existing cancellation outcome only when the operation's own stop request accounts for it before publication. Keep publication success if cancellation arrived after commit and keep an unsolicited I/O abort diagnostic.
- Verify gated stop during export, an unrelated I/O abort, and a cancellation arriving after publication. Assert saved bytes and existing modal behavior. [Export completion](../../../src/RedMonitor.cpp#L3477) · [Exporter](../../../src/MonitorFileExporter.cpp)

### RM-05 Report or recover a terminated settings watcher

- [x] Route unexpected allocation according to the owning failure policy. If the watcher intentionally recovers from resource exhaustion, expose the unavailable state and use a bounded restart or stat path so live reload cannot silently die. Preserve thread ownership and automatic join.
- Verify allocation failure during directory watching, explicit stop, and valid change delivery after any recovery. [Watcher](../../../src/SettingsWatcher.cpp#L112)

### RM-06 Settle migration and save admission off the UI path

- [x] Treat a corrupt or unreadable legacy candidate separately from valid later candidates. Keep the original and continue permitted search when safe. Import the old profile before publishing new canonical defaults, with a creation guard and winner reload for concurrent first start.
- [x] Watch the actual profile directory or a bounded parent while it is missing, then re-arm on creation. Measure broad subtree notifications and avoid unnecessary reloads. Move the bounded commit-lock wait out of the UI command handling while preserving file version ownership and completion ordering. Materialize a safe profile when Open Settings File needs one.
- Verify corrupt first/valid second import, first-start race, absent directory creation, held writer, and existing profile preservation. [Settings migration](../../../support/SettingsStore.cpp#L6393) · [Watcher root](../../../src/SettingsWatcher.cpp#L112) · [Settings contract](../../Core/Core_Settings.md)

### RM-07 Make worker crash coverage and marker recovery explicit

- [x] Set the required stack reserve on owned worker entry points where applicable, and use the existing crash seams to verify a worker fault. Define a safe retirement or quarantine path for an unreadable marker that preserves the report and avoids repeated stale notices. Respect exact report identity.
- Verify unreadable marker, corrupt marker, valid dump and competing marker replacement on restart. [Crash marker handling](../../../src/CrashReports.cpp#L303) · [Crash contract](../../Core/Core_CrashHandling.md)

## 3. SDK footprint, settings extraction, and packaging

### RM-08 Verify the UTF-8 producer budget and chrome pin

- [x] Measure actual nested stack use for enabled UTF-8 logging on the supported profiles. Size checks must distinguish bytes in the original UTF-8 from output UTF-16 units. Bound conversion and truncation without regressing the disabled zero-allocation path or changing the client wire contract. Audit public header dependencies only after known consumers build with the intended include surface.
- [x] Compare toolbar and status integration with the locked DxUi behavior. Carry a library-required change through the receiving plan. Test long multibyte input, invalid UTF-8 according to the SDK contract, and disabled logging. [Client header](../../../include/RedMonitor/Client.h#L254) · [Consumption contract](../../Build/Build_Consumption.md)

### RM-09 Narrow the settings and message closure after classifying compatibility

- [x] Identify actual references to the imported RedSalamander DTOs, `WndMsg` constants and resource strings. Split live, migration-only, and unused fields before deletion. Narrow serialization and schema together while preserving accepted unknown values and old-profile import. Remove dead strings and compile-time dependencies as separate low-risk changes.
- Verify legacy import, round trip with unknown fields, editor-opened canonical settings, and unchanged consumer SDK identity. Measure serialization or build improvement before claiming a runtime benefit. [Settings store](../../../support/SettingsStore.cpp) · [Settings schema](../../SettingsStore.schema.json) · [Extraction plan](../WIP/RedMonitorExtraction_2026-10-21.md)

### RM-10 Make installer rollback and capability claims precise

- [x] Resolve the install root from the package or declared checkout. Test packaged invocation without repo-local `.build` assumptions. Retire only attributable `.previous-*` directories after verified installation, and retain useful rollback on failure.
- [x] Correct capabilities and WIP references against exact receipts. Compare evaluated native policy and pin declaration before adding a missing policy target. If a compiler-free switch is needed, keep the existing hosted compiler-free effect and test the public route. [Installer](../../../Tools/Install-RedMonitor.ps1) · [Capabilities](../../../capabilities.json) · [CI policy](../../Build/Build_UnifiedCI.md)

## Delivery and closeout

- [x] Under **CI-03**, bind the executed clean-extraction result to the archive and architecture. Preserve the Regression receipt's actual scope and intentionally run LiveEtw and ContainedInstallation where planned. Test the smoke skip and failure paths before a production receipt can pass. Coordinate the shared engine change before deprecating older receipt shapes.
- [x] Verify CI-01/02 at the receiving pin and CI-04 at the supported naming check. Update owning transport, settings, failure, and installer contracts as fixes ship. Link per-source evidence and explicitly accepted deferred work before moving this record to Done. [Validation](../../Testing/Testing_Validation.md) · [Run evidence](../../Testing/Testing_RunEvidence.md)

## Verified closeout

[PR #198](https://github.com/RedSalamanders/RedMonitor/pull/198) delivered RM-01 through RM-10. [PR #199](https://github.com/RedSalamanders/RedMonitor/pull/199) repaired the hosted installer receipt handoff after the initial x64 tooling failure. The six local build profiles, x64 runtime matrix, focused WARP scenarios, native ARM64 diagnostics and contained installation all passed. Native x64 and ARM64 Release Regression and executed clean extraction are qualified at `d49fe24482d6eacab04e5fe5b69d965d96d17ac4`. [Native ARM64 Release Full](https://github.com/RedSalamanders/RedMonitor/actions/runs/46904416834) · [Both Release architectures](https://github.com/RedSalamanders/RedMonitor/actions/runs/46905447837)

The [evidence packet](../../../Measurements/RedMonitorEcosystemAudit_2026-12-02/README.md) records each finding, exact revisions, tested receipt roles, archive SHA-256 values and the paired WARP results. [Extraction S4](../WIP/RedMonitorExtraction_2026-10-21.md#8-s4-independent-settings-naming-and-support-reduction) owns the broader private DTO removal and settings compatibility work. The extraction and adoption plan owns consumer rollout, desktop interaction, IME and accessibility qualification.
