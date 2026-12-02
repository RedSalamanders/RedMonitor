# RedMonitor ecosystem audit evidence

The product changes merged in [PR #198](https://github.com/RedSalamanders/RedMonitor/pull/198) at `bcb342ff90579cdfcc0e47c6aa8f2d08b993159c`. The product tree matched the locally tested `bba257761638a1dab9775683027060267b565e83`. [PR #199](https://github.com/RedSalamanders/RedMonitor/pull/199) repaired the hosted installer receipt handoff. Its published commit `d49fe24482d6eacab04e5fe5b69d965d96d17ac4` has the same tree `a8b145ef36be94a472bb87243b821a9b05e484fe` as the locally tested `fdd26d8d32b0107adf74cb80f5e0c6c5928dd4ee`. All runs used CI engine `deca88d3d3d23e564ae468fabcc10af5fca98ae7` and DxUi source `f2e328a0a26a18ca66bf4b2aea77bf010c9515e1`.

## Local validation

PrePush returned `FULL_PASSED; repository NOT_EVALUATED` on both submitted revisions. The six builds on each revision completed with zero warnings and errors. After the receipt repair, the runnable x64 profiles passed the following suites.

| Profile | Native Regression and LiveEtw scenarios | Additional evidence |
| --- | ---: | --- |
| x64 Debug | 20 | Worker, watcher and layout crash probes produced matching dumps. |
| x64 Release | 13 | Test-disabled production viewer, executed clean extraction and 19 contained installation controls. The hosted ReleaseTest builds cover the test-only cases. |
| x64 ASan Debug | 22 | Real ASan detection of the deliberate overflow and independent crash probes. |
| ARM64 Debug, Release and ASan Debug | Cross-builds | The native ARM64 results are recorded below. |

The focused x64 WARP fixture preserved the active text format, rolled back partial backbuffer construction, recovered from a failed brush, retried transient EndDraw and recovered from Present device loss. Persistent draw failure finished with two paint dispatches, two frame attempts, zero presents and no pending update. A display change rearmed rendering. The fixture ran without taking desktop focus.

The local archive is under the isolated checkout's `.build/audit-evidence/`. The `exact-local-receipt-repair.json` index identifies the final build artifact hashes, the three scenario receipt paths and SHA-256 values, and the contained installation receipt. The original source-bound builds are indexed in `exact-local-results.json` and their original receipt bytes are retained under `local-bba2577-build-receipts/`. `render-faults-bba257761638/` retains the exact build receipt and raw WARP output. Local runtime evidence is x64 and uses synthetic fixtures.

## Hosted validation

The first automatic Release run built x64 successfully, then its tooling fixture stopped the gate before x64 native execution. The timestamp selector could choose an older receipt or miss a new one. The new fixture reproduces the older receipt selection with controlled file timestamps, then passes on the path-based repair. The original attempt's ARM64 Regression passed. [Original run](https://github.com/RedSalamanders/RedMonitor/actions/runs/46900388640) · [Receipt repair](https://github.com/RedSalamanders/RedMonitor/pull/199)

| Native qualification | Published source | Verified result |
| --- | --- | --- |
| ARM64 Debug Full | `bcb342f` | 20 scenarios with LiveEtw. [Run 46899442819](https://github.com/RedSalamanders/RedMonitor/actions/runs/46899442819) |
| ARM64 ASan Debug Full | `bcb342f` | 22 scenarios with LiveEtw and actual ASan detection. [Run 46899451289](https://github.com/RedSalamanders/RedMonitor/actions/runs/46899451289) |
| ARM64 Release Full after the repair | `d49fe24` | 20 scenarios with LiveEtw, then a separate test-disabled Release build and all 19 contained installation controls. The adapter retained the new run's receipt. [Run 46904416834](https://github.com/RedSalamanders/RedMonitor/actions/runs/46904416834) |
| Automatic Release | `d49fe24` | 19 Regression scenarios and a Release assertion probe on each architecture. The global test gate preceded both production builds. Both production ZIPs passed clean-extraction smoke, and the final acceptance job passed. [Run 46905447837](https://github.com/RedSalamanders/RedMonitor/actions/runs/46905447837) |

The qualified batch was version `0.1.418` with native input digest `66f6831c6814d3242eb5732f0533dcb5438a1876bc8928cfc75012bcec8887ad`. The downloaded admission descriptor, both Regression receipts, both production smoke receipts and the ZIP bytes passed the pinned engine's Complete verifier for attempt 1.

| Production archive | Verified SHA-256 |
| --- | --- |
| `RedMonitor-x64-Release.zip` | `7d4a905691d1d41aeeb31e68ed10b53d2bea50df6a97c6ea480199961a67bd48` |
| `RedMonitor-ARM64-Release.zip` | `9e3b533277ef1f232ccda94c694e966a9b8b950f9210e3680d14347c797ac988` |

The downloaded receipts and verification reports are under `.build/audit-evidence/hosted/`. The exact Full ARM64 Release scenario receipt has SHA-256 `72B7BF9C607C593470A6D17681730D303BBD226EDAEC4E33337729C9EE3EEAB9`. Its contained installation receipt has SHA-256 `5762806F255D7D911AA15DB9CD692AA1286052AC254B5B343E7362B07A61A9D2`.

The receiving check for CI-01, CI-02 and CI-04 is recorded at the exact shared pin. The pinned engine's CI-03 controls cover missing, skipped and failed smoke evidence. This batch additionally proves successful actual smoke against both retained archives. [Receiving PR #196](https://github.com/RedSalamanders/RedMonitor/pull/196) · [Engine PR #139](https://github.com/RedSalamanders/.github/pull/139) · [Engine controls](https://github.com/RedSalamanders/.github/actions/runs/46850326105)

## UTF-8 producer stack

The exact SDK roundtrip sends 47,967 UTF-8 bytes that decode to 15,989 UTF-16 code units. The 11-unit application prefix fills the 16,000-unit wire budget. The tests also check malformed and oversized input, the disabled path, and the delivered payload. Stack measurements are actual committed bytes on isolated worker threads and are reported at page granularity.

| Native profile | Before (bytes) | Short (bytes) | Maximum (bytes) |
| --- | ---: | ---: | ---: |
| x64 Debug | 8,192 | 45,056 | 45,056 |
| x64 Release | 8,192 | 36,864 | 36,864 |
| x64 ASan Debug | 16,384 | 40,960 | 40,960 |
| ARM64 Debug | 8,192 | 40,960 | 40,960 |
| ARM64 Release | 4,096 | 36,864 | 36,864 |
| ARM64 ASan Debug | 8,192 | 40,960 | 40,960 |

The initial local x64 Release sample reported 40,960 committed bytes for both payload sizes. The table uses the corresponding results from final local PrePush and the witnessed hosted native runs.

## Paired x64 Release WARP fixture

The baseline was published `ce7101338e2e19d7f58c96ed593eb990e8e4760c` and the candidate was `bba257761638a1dab9775683027060267b565e83`. Both paired runs used the pinned x64 Release WARP chrome fixture with a 512-event burst and one scrollback paint. The receipt follow-up changed the hosted adapter, its tooling fixture and documentation. The measured viewer and SDK sources are identical between the product merge and receipt follow-up.

The comparison columns show the median of five paired block percentage changes. The same-binary column shows the five-block range when both roles ran the identical candidate executable.

| Metric | First comparison | Mixed-order repeat | Same-binary range |
| --- | ---: | ---: | ---: |
| Append-to-visible p95 | −1.36% | +0.74% | −12.12% to +9.34% |
| Total frame p95 | −10.82% | +0.82% | −12.62% to +12.96% |
| Total frame p99 | −9.41% | +1.30% | −10.38% to +9.03% |
| Present p95 | +13.54% | −11.79% | −49.64% to +58.52% |
| Scrollback slice | +6.08% | +2.87% | −14.61% to +6.32% |

Present p95 reversed direction in the mixed-order repeat. The median scrollback difference dropped from 1,547 µs to 609 µs. Each invocation measured a single scrollback paint, so that metric is one observation per invocation rather than a tail distribution. Within the same-binary run, scrollback varied by up to 3,673 µs between role means. All 60 fixture observations passed. These measurements cover the hidden WARP fixture.

| Study directory under `.build/paired/` | Schedule | SHA-256 of `evidence/study.json` |
| --- | --- | --- |
| `315f613513a2` | Seed 20261202, five BAAB blocks | `4BF8E1F95DA66573276D50F53955962A51FC9B70089D0486ED66A196190AABC0` |
| `dfc68b6dc55b` | Same binary in both roles, seed 20261202 | `B9B9A4BDB113ECE90628B0E7BB97AD13384A02E782206014B34585552B5BEA32` |
| `665894bcd7e8` | Seed 20261204, BAAB/ABBA/ABBA/ABBA/BAAB | `4DE55EB430D6202BFED0C2F4D174B6952B211E9166441DCC4A39DC4728940036` |

## Audit findings and verification

| Finding | Change and witnessed behavior |
| --- | --- |
| RM-01 | Settings and export hold the ordinary parent chain and reject reparse leaves and ancestors. The local file fixtures check writer contention, refusal without modification and guarded classic replacement. |
| RM-02 | Graphics resource construction rolls back as a unit. The viewer preserves the active format, handles failed brushes, makes one automatic paint retry and stops the caret wakeup on terminal failure. The WARP and layout-allocation fixtures cover recovery and failure. |
| RM-03 | The ETW callback owns the delivery endpoint. Scenario coverage coordinates an admitted callback across revoked window delivery, failed worker construction and ordered shutdown. LiveEtw additionally verifies actual provider delivery. |
| RM-04 | Export reports a requested pre-commit abort, an unsolicited I/O abort and a completed publication as distinct outcomes. The tests check bytes as well as status. |
| RM-05 | The watcher follows the actual profile through missing ancestors and re-arms when directories appear. The fixture observes an unrelated directory notification without waking the settings UI, then sees the profile change and the worker join. The allocation probe exercises the fatal path. |
| RM-06 | Legacy selection skips unusable candidates, and concurrent first start reloads the winning canonical profile. The settings editor waits for the writer on its worker. Tests hold the real owner lock and cover existing settings, missing directories and concurrent creation. |
| RM-07 | Owned workers reserve crash-handler stack and set their MSVC termination handler. Crash-store scenarios exercise denied marker reads, corrupt notices, valid reports and a competing publication. They preserve report files and consume only the guarded notice. |
| RM-08 | The producer uses one bounded UTF-16 staging buffer for enabled UTF-8 logging. LiveEtw witnesses the wire limit and payload. The pinned WARP fixture verifies the DxUi toolbar and status integration. The public header keeps the existing include surface. |
| RM-09 | Serialization emits the viewer-owned typed settings and retains unknown canonical members and supported legacy values. Three consumed message constants remain, and the unused resource string was removed from the base resource and all satellites. |
| RM-10 | The installer resolves its packaged entry point, verifies staged and published files, rolls back a failed replacement and removes only attributable backups. The 19 controls cover user-added backup files and empty directories, package identity, missing payload, tampering and reparse points. MSBuild evaluation verified all six native profiles against the declared policy. |

The [extraction plan](../../Specs/Plans/WIP/RedMonitorExtraction_2026-10-21.md) retains the broader private DTO removal, consumer cutover, desktop interaction, IME and accessibility work. The wider GPU and desktop qualification is tracked by S8 of the same plan.
