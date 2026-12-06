# How it works

## The fault

A decoder outputs frames in presentation order. Near some keyframes, `OMX.MTK.VIDEO.DECODER.HEVC` on the test device broke that rule. Take the last frames before a keyframe in **presentation order**, A B C D, with E the keyframe. In decode order, D was queued before B and C.

- **Shown:** `A D B C E` — one frame forward, two back, then on.
- **Labels Kodi received:** `A`, `D` (its real timestamp), then `D+16 ms`, `D+32 ms`, then `E`.
- **The real timestamps** of B and C never came back from the decoder.

Two things kept this hidden:

- The labels never go backwards, so a check for timestamps that decrease (for example the patch in Kodi issue #29675) never fires.
- Buffer levels look normal, so network or cache diagnostics show nothing either.

## How it was established

1. **Compare decoder input and output timestamps** in a Kodi debug log, with the `video` log component on. Some output timestamps never appear among the queued input timestamps, and some input timestamps never come back. Each time this showed up as a jump of about +125 ms followed by +16 ms steps.
2. **Find where it happens.** The source had a closed GOP with an IDR about every second and hierarchical B-frames. Every anomaly sat on the last frames before an IDR, but only some IDRs were affected (4 of about 32 in one 35-second window). That is consistent with timing inside the decoder; the exact firmware mechanism is unproven.
3. **Prove what is on screen.** Timestamps alone cannot tell "right frames, wrong timing" from "frames in the wrong order". A phone filmed the TV at 120 fps, and each filmed frame was matched against a reference software decode of the same file: perspective-corrected, compared on high-pass detail, in two separate image regions. Two independent events showed `A D B C E` in the same run whose log had the signature. A clean diagnostic run without the signature proves nothing, because the fault is intermittent.

The fixtures in `tests/fixtures/` come from such runs (decoder events only, shifted timestamps). The expected frame order in the tests comes from the filmed frames, not from the code under test.

## The workaround

`CMediaCodecOutputReorder` is plain C++ with no Android dependencies. It works in the decoder's timebase (`presentationTimeUs`).

1. **Ledger.** Every timestamp actually queued to the decoder is recorded; a retry that queued nothing is not. A reported timestamp within ±2 µs of a queued one counts as that frame, which covers the decoder's rounding.
2. **Hold.** When a frame comes out with a queued timestamp, Kodi checks whether queued frames that belong between the last handed-out frame and this one are still missing. They can only be late. If 1–3 are missing and the frame comes at most 200 ms after the last one, Kodi holds it (D).
3. **Recognise the late frames.** A following frame is taken as late only if its label meets all three conditions:
   - it was never queued;
   - it is 12–20 ms above the previous label (the decoder uses 16 ms);
   - it is below the next queued frame after D.

   Such a frame gets the earliest missing timestamp. A late frame that kept its real timestamp is accepted as well.
4. **Release.** When no frames are missing any more, D is handed over after them.
5. **Fall back.** If the next frame does not fit, D is handed over first, then that frame unchanged, which is the decoder's own order.
   - A frame without a timestamp, a drain, or an input without a timestamp turns reordering off until the next flush.
   - Expiry is checked by `GetPicture()`: the next codec poll after more than 250 ms hands D over. There is no independent timer, so a pause or stalled polling can keep it held longer in wall-clock time.
   - At end of stream D is handed over.
   - On a flush or seek D is dropped without being shown, like every other frame then.

Only one frame is ever held. The late frames go out as soon as they arrive, with their real (earlier) timestamps, so Kodi's player schedules them normally. D waits roughly one to two frame times.

## Gate

`CDVDVideoCodecAndroidMediaCodec::Open()` creates the guard only if **all** of these hold:

- Surface rendering (`videoplayer.usemediacodecsurface`, the default);
- mime `video/hevc`;
- decoder name starting with `OMX.MTK.VIDEO.DECODER.HEVC`;
- the stream is **not** signalled as Dolby Vision. Dolby Vision is excluded even when it is decoded by the HEVC decoder; it was not part of the captured evidence.

The log says `keyframe output reorder enabled`, or `keyframe output reorder off for Dolby Vision`. Every other decoder runs Kodi's original code path.

## Integration in Kodi

`DVDVideoCodecAndroidMediaCodec` keeps one extra `VideoPicture` slot for the held frame, or for a frame that waits one call to be handed over. Every decision of the guard is carried out by `CMediaCodecOutputReorder::Apply()`, which decides what goes out now and what waits. The same function is used by the tests' fake codec. Buffer ownership follows Kodi's existing rules:

- **Handing over a frame** releases the caller's previous buffer exactly once.
- **Reset and dispose** release the held buffer to the decoder without rendering, before the decoder is flushed.
- **Drain:** before `SignalEndOfStream()` releases every outstanding output buffer, the held frame is handed over and reordering stops.

## Logging

At INFO level:

- `keyframe output reorder enabled`
- `put late pictures back before pts:…` — one per corrected event
- `handing over held pts:… unchanged (…)` — a fallback or expiry

DEBUG adds one line per hold and per restored frame. (Note: on the tested Fire TV Stick 4K Max 2nd gen, Kodi debug logging writes to storage on the calling thread and can itself stall playback during slow storage windows; keep debug logging off for ordinary viewing.)

## Prevention patch (under test): keyframe gap

`patches/0002-MediaCodec-hold-MediaTek-HEVC-keyframes-for-30ms-gap.patch` (applied optionally on top of `0001` via `scripts/prepare-source.sh --with-gap`) takes a different approach: instead of correcting out-of-order outputs after the fact, it avoids the feeding-timing trigger that sets the fault off on the test device (see [FINDINGS.md](FINDINGS.md#december-2026-what-sets-the-fault-off)).

`CMediaCodecKeyframeGap` is standalone C++ with no Kodi header dependencies:

1. **Read-only NAL check before `Convert()`.** In `AddData()`, before `CBitstreamConverter::Convert()` can mutate SPS/PPS state, `InspectPacketNal()` checks whether the packet contains an HEVC IRAP NAL unit (BLA/IDR/CRA, types 16–21) in either length-prefixed (`hvcC`) or Annex-B framing.
2. **Non-blocking 30 ms gap.** If the packet is a keyframe and less than 30 ms have elapsed (`CLOCK_MONOTONIC`) since the preceding successful picture `queueInputBuffer()` return, `AddData()` returns `false` without sleeping or releasing its input buffer. `VideoPlayer` keeps packet ownership, continues draining output, and offers the packet again on its next turn. Negative elapsed time bypasses the hold; a non-keyframe arrival, queue failure, `Reset()`, or `Dispose()` cancels any pending hold cleanly.
3. **Gate.** The rule runs only for Surface rendering, `video/hevc`, decoder names starting with `OMX.MTK.VIDEO.DECODER.HEVC`, and exact rational frame rate `<= 30` fps. Above 30 fps or when the frame rate is unknown, the gap rule is disabled with an explicit `gate_reason` while the watch stays on.
4. **Observation-only watch by default.** In default config A (`gap_us=30000`, `guard=watch`), `CMediaCodecOutputReorder` is off and `CMediaCodecKeyframeGap` inspects every raw pre-guard output timestamp against a bounded 512-entry per-epoch input ledger, counting invented (`> 1000 µs` from any queued input) and intra-epoch descending outputs without correcting them so any miss stays visible. Setting `gap_us=0` and `guard=correct` in `special://profile/mtkgap.conf` restores the unchanged `0001` reorder guard.

Configuration, durable session summaries (`special://profile/mtkgap-playbacks.log`), and debug-only offline recount records are documented in [KEYFRAME-GAP.md](KEYFRAME-GAP.md).

## What the tests prove, and what they do not

**`tests/run-tests.sh`:**

- **Reorder guard (57 checks):**
  - **Captured runs:** two decoder sequences replayed through a fake codec that uses the real `Apply()`:
    - the two filmed events come out in filmed order with their buffers;
    - every substituted label gets back exactly the missing timestamp;
    - frames leave in presentation order, each exactly once;
    - nothing changes outside the events;
    - no false hold in about 5,300 frames.
  - **Hand-written cases:** the pattern itself, clean stream, flush/EOS/drain/expiry, far-away label, near-repeat (+1/+2 µs), step/bound/gap/missing-count limits, duplicate input timestamps, frame without a timestamp (`A D X E`), and dropped late frame.
- **Keyframe-gap & watch (when patch 0002 is applied; 152 checks + offline debug recount):**
  - Config parsing, exact rational `<= 30` fps boundary and conservative `unknown_fps` bypass, `Reconfigure()` gating, non-blocking hold/deferral/entry-gap/hold-duration accounting, backwards-clock bypass, cancellation on non-keyframe/queue-fail/reset/dispose, HEVC/AVC NAL classification, duplicate PTS, epoch-reset seek safety, 512-entry overflow -> `LOST_COVERAGE`, invalid PTS accounting, 200,000-frame (~2.3 h) boundedness, 64-label event cap, and 1 MiB log rotation.
  - All five shifted hardware fixtures replayed through the production watcher (`timing-run.txt`, `filmed-run.txt`, `gap-control-1.txt`, `gap-control-2.txt`, `gap-treatment-1.txt`) and cross-checked with `tests/recount_gap1_debug.py` (bounded online mirror + unbounded full-history-per-epoch ledger).

**`tests/run-controls.py`:** the behaviour before the reorder workaround, 13 deliberate reorder breaks, a fixture cut before the first filmed event, and (when patch 0002 is applied) 11 deliberate keyframe-gap/watch mutations plus 15 whole-log, session-boundary, chronology, cancellation, overflow-ambiguity, and missing-record recount controls. Each must make the tests or validator fail.

**Not covered:**

- Android's MediaCodec, real buffer reference counts, the renderer and A/V sync. These were checked only by reading the code and by real playback on the one test device.
