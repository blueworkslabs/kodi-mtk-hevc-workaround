# Keyframe-gap prevention patch (under test)

`patches/0002-MediaCodec-hold-MediaTek-HEVC-keyframes-for-30ms-gap.patch` applies on top of `patches/0001-*.patch`. It is a **prevention patch under test** for Kodi 21.3: it avoids the feeding-timing trigger observed on the test device instead of reordering frames after the decoder misbehaves.

Why the decoder misbehaves is still unknown. See [FINDINGS.md](FINDINGS.md#december-2026-what-sets-the-fault-off) for the measurements and limits.

## Configuration (`special://profile/mtkgap.conf`)

Plain `key=value` text file in the Kodi profile directory (`#` comments and blank lines ignored). Read on every `CDVDVideoCodecAndroidMediaCodec::Open()`. When the file is absent or empty, Kodi runs in **config A**:

| Config | `mtkgap.conf` | `mode` | Keyframe gap | Output guard |
|---|---|---|---|---|
| **A (default)** | *(absent, or `gap_us=30000` and `guard=watch`)* | `A` | 30,000 µs (<= 30 fps) | watch only (no correction) |
| **B (reorder reference)** | `gap_us=0` and `guard=correct` | `B` | off | `patches/0001` reorder guard + raw pre-guard watch |
| **C (control)** | `gap_us=0` and `guard=watch` | `C` | off | watch only |

- `gap_us`: minimum gap in microseconds from the previous successful picture `queueInputBuffer()` return to a keyframe's submission (`0` disables the rule; clamped to `0..5000000`).
- `guard`: `watch` (default, counts decoder events without correcting them so any miss stays visible) or `correct` (enables the unchanged `0001` reorder guard for non-Dolby-Vision MTK HEVC while keeping the watch on raw pre-guard outputs).

## Gate

The watch is active for MediaCodec **Surface** rendering, mime `video/hevc`, and decoder names starting with `OMX.MTK.VIDEO.DECODER.HEVC` (Dolby Vision included for the gap rule and watch; excluded from `guard=correct`, as in `0001`).

The keyframe-gap rule activates only when the exact rational frame rate is `<= 30` fps (`fpsrate / fpsscale <= 30`). It is **disabled** above 30 fps (`gate_reason=high_fps`) and when the frame rate is unknown or invalid (`gate_reason=unknown_fps`); in both cases the watch stays on and the reason is logged so an unprotected session is not misread as a failure of the rule. Bypassed decoders (`no_surface`, `non_hevc`, `non_mtk_decoder`) also log open and dispose records with `watch_active=0`.

## Playback summary file (`special://profile/mtkgap-playbacks.log`)

Every codec session appends two flushed/synced lines with a matching session id (`sid`), so an abrupt termination leaves an unmatched `session_start`. When the file reaches 1 MiB it is rotated to `mtkgap-playbacks.log.<timestamp>` without overwriting earlier archives; write failures log an error and set `log_failed=1`.

```text
kind=session_start sid=example-1 utc=2026-01-01T00:00:00Z decoder=OMX.MTK.VIDEO.DECODER.HEVC mime=video/hevc surface=1 dv=0 res=3840x2160 fps=24000/1001 mode=A guard=watch cfg_gap_us=30000 eff_gap_us=30000 gap_active=1 watch_active=1 gate_reason=active
kind=session_end sid=example-1 utc_start=2026-01-01T00:00:00Z utc_end=2026-01-01T00:03:00Z dur_s=180 decoder=OMX.MTK.VIDEO.DECODER.HEVC mime=video/hevc surface=1 dv=0 res=3840x2160 fps=24000/1001 mode=A guard=watch eff_gap_us=30000 gap_active=1 watch_active=1 gate_reason=active epochs=1 resets=0 inputs=4353 outputs=4349 keyframes=191 held=124 deferrals=146 cancelled_holds=0 min_gap_enter_ms=33.55 min_gap_return_ms=33.83 max_hold_ms=99.10 events=0 invented=0 descending=0 near=0 lost_coverage=0 ledger_evictions=0 invalid_in_pts=0 invalid_out_pts=0 input_fail=0 log_failed=0
```

## Kodi log lines (`kodi.log`)

At normal (`INFO`) log level, no per-frame lines are written:

- `mtk_gap open ...` on `Open()` (and `mtk_gap reconfigure ...` if `Reconfigure()` reuses the codec).
- `mtk_gap event ...` whenever a burst of invented (`> 1000 µs` from any queued input PTS in the epoch) or intra-epoch descending raw outputs closes after `>= 0.5 s`, on `Reset()`, or on `Dispose()`. `ctx_last_kf_*` is contextual (most recently queued keyframe in the epoch), not causally matched to the delayed output.
- `mtk_gap dispose ...` on `Dispose()`. Non-zero `lost_coverage`, `ledger_evictions`, `invalid_in_pts`, `invalid_out_pts`, or `log_failed=1` means the session is not clean exposure.

### Debug-only records and caution

> **Caution about debug logging:** on the tested Fire TV Stick 4K Max (2nd gen), Kodi writes each debug log line to storage on the calling thread. Two gap-on debug passes stalled and re-synced, with repeated 33–50 ms intervals around logging sites. Shorter slow intervals also appeared with the rule off, without audio starvation in those controls. This is consistent with logging-related disturbance, not a direct measurement of storage-write latency. Leave Kodi debug logging **off** for normal viewing; the `INFO` lines and `mtkgap-playbacks.log` already record session counts, `gate_reason`, and holds.

When Kodi debug logging is enabled specifically for short verification captures, `mtk_gap_dbg` (`ep`, `q`, `kf_cancel`, `qfail`, `out`, `out_invalid`) records every queued input, cancelled hold, and raw pre-guard output. `tests/recount_gap1_debug.py` independently recounts keyframe entry gaps (`enter_ns - prev_ret_ns`), hold durations (`enter_ns - first_defer_ns`), and output classifications using both the bounded 512-entry online ledger and an unbounded full-history-per-epoch ledger:

```sh
python3 tests/recount_gap1_debug.py /path/to/kodi.log \
  --expect-mode A --expect-decoder OMX.MTK.VIDEO.DECODER.HEVC \
  --expect-mime video/hevc --expect-surface 1 \
  --expect-gate-reason active --expect-min-gap-ms 30 --require-clean
```
