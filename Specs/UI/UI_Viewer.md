# Viewer window

Status: current normative contract
Last reviewed: 2026-11-19

This contract owns what the viewer window does on the UI thread: how the log view measures, filters, renders and
hit-tests lines, and how ETW batches and worker results reach it. The document it shows is owned by
[architecture](../Core/Core_Architecture.md), and the ETW session that feeds it by [transport](../Core/Core_Transport.md).

## Top-level window ownership

The UI thread owns the top-level window through a `MonitorWindow` and its `wil::unique_hwnd`. `WM_NCCREATE`
binds the instance supplied to `CreateWindowExW` and subsequent messages dispatch through it.
`WM_NCDESTROY` drains posted payloads and detaches the instance and window handle.

The top-level window forwards each `WM_SETTINGCHANGE` once to each attached toolbar and status child
before refreshing the viewer theme. Each child retains the normal DxUi message path. The re-show test
waits for actual render progress, dispatching child messages even when the frame pacer defers a paint.
The chrome and scrollback self-test processes disable window ghosting before creating their windows so
the real child hosts receive paints during long synchronous fixtures. Normal viewer launches retain
Windows ghosting.

**File > Open Settings File** opens the current viewer profile with the Windows file association. The viewer reports
an open failure with the resolved path. Hidden harness runs verify the command label without opening an editor.

## Rendering and filtering

The viewer uses one device-loss predicate for partial draws, full draws and presentation. On
`D2DERR_RECREATE_TARGET`, `DXGI_ERROR_DEVICE_REMOVED`, `DXGI_ERROR_DEVICE_RESET`,
`DXGI_ERROR_DEVICE_HUNG` or `DXGI_ERROR_DRIVER_INTERNAL_ERROR`, it discards device-dependent
resources, resets presentation state and requests a full redraw to rebuild the view.

A failed brush, device setup, draw or present consumes the same one-retry frame budget. An ordinary frame
failure can retry on the existing device. A known device loss discards it immediately. Failed construction or
target resize leaves no partial device set. A consecutive failure on the retry suspends rendering and retires
the caret timer. A viewport size, DPI or display topology change opens a new retry budget. Persistent failure
leaves no retry paint pending. The view and its document remain available for commands and file export.

A text format is published only after DirectWrite creates and configures it. A format failure keeps the last
working setting. Failed asynchronous layouts preserve the last accepted slice and the failing request identity.
Another layout after such a failure requires a fresh request from a view or document change. Allocation failure
follows the host's fatal policy before publication.

The viewer owns its Direct3D, DXGI, Direct2D and DirectWrite interfaces through
`wil::com_ptr_nothrow`. COM queries use checked results and follow the viewer's existing recovery paths.

Launch with `--warp` to use software rendering for the log view, the toolbar and the status bar.
The log view keeps that choice when it recreates its device. Ordinary launches try the hardware adapter
that owns the top-level window's monitor, then the default hardware adapter, then WARP. Moving to a monitor
owned by another adapter discards the device resources and schedules a full repaint on that adapter.

Severity filter changes update the visible-line index table without marking retained source
lines dirty for width remeasurement; background width measurement samples at most 32 dirty candidate
lines per pass and never falls back to synchronous UI-thread DirectWrite layout when threadpool
admission fails. In auto-scroll mode, `ColorTextView` renders and hit-tests through the bounded tail
layout (supporting both unfiltered and filtered views with per-line severity and user color spans)
without triggering full-document or virtual-slice fallback layouts during `WM_PAINT`.

## Publishing to the UI thread

ETW batch delivery coalesces `kColorTextViewEtwBatch` window messages so at most one batch notification
is queued at a time, and paces immediate `UpdateWindow` repaints during sustained batch arrival to at
most 60 Hz (16 ms) so Win32 input and menu messages are never starved. GUI result payloads use the
registered token mechanism and are drained at WM_NCDESTROY. Each ETW callback holds the bounded inbox by
ownership. Window teardown revokes its destination under the same lock used for posting. An admitted callback
can then finish by discarding its record. Permission denial is visible and recoverable without file-view loss.
