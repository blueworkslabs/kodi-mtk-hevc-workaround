# Findings: why does ExoPlayer not show the fault?

A Kodi maintainer asked on [issue #29675](https://github.com/xbmc/xbmc/issues/29675) whether Kodi sets up or drives the decoder wrongly, since ExoPlayer does not show the problem. This page sums up what we tested to answer that, and where we stopped.

**Short answer:** in our November tests, the specific setup and buffer-handling differences we tested did not explain the fault, and non-blocking polling reduced timestamp-anomaly events from 22 to 11 in a randomized comparison without eliminating them. In December 2026 we found what sets the fault off on the test device: queueing a keyframe within about 20 ms of the preceding input. Holding keyframes back for a 30 ms gap removed the timestamp signature in a 16-pass randomized comparison (see [December 2026: what sets the fault off](#december-2026-what-sets-the-fault-off) below). That prevention patch (`patches/0002-*`) is **under test**; why the decoder misbehaves is still unknown, and neither patch is established as universally correct.

## Setup

- **Device and content:** one Fire TV Stick 4K Max (2nd gen), `OMX.MTK.VIDEO.DECODER.HEVC`, Surface output, one 4K HDR10 HEVC title at 23.976 fps, the same one-minute scene every time (three minutes for the last comparison). Display mode and tracks were held fixed within each comparison.
- **Players:** Kodi 21.3 and Media3 (ExoPlayer) 1.11.1, both as lab builds that record every call at the MediaCodec boundary: inputs, outputs, releases, flushes.
- **Screening:** complete traces were checked for output timestamps that were never queued, missing input timestamps, and descending output timestamps. SIGNATURE denotes the investigated pre-keyframe anomaly pattern (see [HOW-IT-WORKS.md](HOW-IT-WORKS.md)); CLEAN means no detected timestamp anomaly, not proof of correct pixels. Failed acquisition checks were not counted as clean runs.
- **Evidence:** timestamp measurements, not pixel comparisons. The Media3 transplant conditions below had at least 3 runs each, with unchanged controls collected alongside the experimental program; not every condition used alternating order. The final Kodi comparison used randomized treatment order within blocks.

## Results

**Unmodified Kodi:** repeatedly showed the signature in early controls, but later controls were not uniformly faulty (7 of 8 in the final comparison). Fault locations and counts varied between runs.

**Unmodified Media3:** timestamp-clean in the accepted measured runs. Separate viewing of the official demo was reported smooth; the individual transplant runs were not all visually assessed.

**Kodi's traits moved into Media3 — all stayed CLEAN:**

| Kodi trait moved into Media3 | Runs |
|---|---|
| omit max-width/height configuration keys | 6/6 CLEAN |
| app holds up to 5 decoded outputs, as Kodi does | 3/3 CLEAN |
| Kodi's exact input bytes | 3/3 CLEAN |
| shallow feeding: cap the app-boundary queued-input minus dequeued-picture balance at 5 (usual observed median 12–13) | 3/3 CLEAN |
| shallow feeding and held outputs together | 3/3 CLEAN |
| timestamps in Kodi's range | 3/3 CLEAN |
| tested Kodi codec-configuration keys and codec-specific data | 3/3 CLEAN |
| combined configuration, exact input bytes, timestamp range, shallow feeding and held outputs | 3/3 CLEAN |

**Media3's traits moved into Kodi — no reliable effect:**

- adding max-width/height: 6/6 SIGNATURE;
- operating rate 23.976: no convincing reduction against interleaved controls;
- Media3's timestamp range: 2 of 3 still SIGNATURE.

**Polling without waiting — a partial mitigation:**

While running, Kodi requests an output-dequeue wait of up to 10 ms; the end-of-stream wait is separate. Media3 used synchronous mode with a non-blocking output check in our controls. With Kodi's running wait set to 0, the median app-boundary input-minus-output balance was typically 6 instead of 4. This is not a measurement of the physical decoder queue, and timeout and feeding effects were not isolated.

- First comparison: 6/6 CLEAN against 6/6 SIGNATURE. It did not replicate that cleanly afterwards.
- Predeclared, randomized comparison: four blocks of four three-minute runs, with two control and two modified runs randomly ordered within each block. All 16 acquisitions were valid and retained, without replacements. **22 control events versus 11 modified events**: 2.75 versus 1.375 events/run. The exact one-sided, within-block randomization test gave **p = 52/1296 = 0.04012**, meeting the predeclared 0.05 threshold. These are grouped timestamp-anomaly events, not counts of visibly bad frames. The signature remained in **7/8 control runs and 6/8 modified runs**; the probability of a faulty run was not halved.
- Two tracing revisions were used in fixed alternating block order. Their descriptive control/modified event totals were 15/4 and 7/7; revision differences are time-confounded, not a tested build effect. The pooled 50% reduction is an observed result, not a guaranteed effect size. The secondary invented-timestamp count was 36 versus 20 (one-sided p = 0.05324).
- A separate exploratory attempt to constrain feeding did not establish whether the benefit came from the output wait itself or changed feeding. Its limit allowed escape behavior and was not an exact match of decoder depth.

That change is in [`experimental/`](../experimental/). It is **not** part of the workaround.

## What we think it means

- The specific codec-facing differences listed above, individually and in the combined condition, did not reproduce the fault in Media3. This narrows the tested explanations; it does not exclude all decoder-configuration differences or configuration–timing interactions.
- What we could not move is the **timing** of Kodi's calls: which thread calls the decoder when, around keyframes, and how Kodi's player and renderer schedule that. [Another commenter](https://github.com/xbmc/xbmc/issues/29675#issuecomment-6615747361) reports reproducing their variant in a plain MediaCodec test app with paced output, outside Kodi, and it disappeared when they drained output as fast as possible. Together with the polling result, a timing-dependent race in the decoder is our leading guess. It is not proven.
- We tried to replay recorded call timing in a standalone app. The final Kodi-style and Media3-style dry runs both exceeded the predeclared timing tolerances; the Kodi-style run also exceeded the harness-delay bound. We stopped under the agreed stopping rule. Their raw timestamp results are not accepted evidence of faithful reproduction or of a causal timing contrast.

## Limits

- One title, one device, one firmware.
- Timestamp evidence only. The polling change was not validated for picture quality, A/V sync, seek, pause or stop behavior, power use, or other decoders. CPU counters were exploratory, not a general performance assessment. Input/output identity checks do not demonstrate pixel correctness.
- The polling change was never tested together with the reorder workaround.
- We do not know the decoder's internal state; "inputs in flight" is counted at the app boundary.

## Where we left it

At the end of the November work, the reorder workaround stayed the recommendation and the polling change was published in `experimental/` so others could try or build on it.

## December 2026: what sets the fault off

**Short answer:** on the test device the fault appears only when Kodi queues a keyframe to the decoder within about 20 ms of the previous input. Kodi's feeding does that at most keyframes; Media3's almost never does. Holding a keyframe back until 30 ms after the previous input removed the timestamp signature in a randomized comparison. The patch is in `patches/0002-*`; it is **under test**, not a finished fix, and why the decoder misbehaves is still unknown.

### Where the gap comes from

- **Kodi** feeds on demand. `GetPicture()` waits up to 10 ms for a decoded picture; when none comes, it asks for the next input. The last pictures before a keyframe produce no output yet (the decoder holds them for reordering), so the wait runs out and the keyframe is queued 11–13 ms behind the previous input.
- **Media3** fills the decoder's input ahead and never waits. Its keyframes land 30 ms or more behind the previous input almost every time.
- The asynchronous MediaCodec path in Kodi master (PR #30666) keeps the same feeding rule. Our test of that path still showed the fault.

### The old traces, read again

For this retrospective table, gap is the interval between consecutive input submissions at a keyframe. The 167 events are clusters of invented output labels mapped to the preceding frame interval of a keyframe; 3 of 278 invented labels did not map and are not represented in that association table. This is not a count of screen bounces.

| | runs | keyframes | events | events at a gap of 30 ms or more |
|---|---|---|---|---|
| Kodi, every arm of the November comparison | 79 | 6,867 | 167 | 0 of 3,080 keyframes |
| Media3, every arm | 37 | 2,220 | 0 | 0 of 2,198 keyframes |

- The largest gap at any event was 18.8 ms. The rate peaks at 11–15 ms (7–10% of such keyframes) and is about 2% below 9 ms.
- This explains the November results. Media3 made shallow stayed clean because its keyframes still came 31 ms or more behind (one exception in 540). Polling without waiting halved the share of closely queued keyframes, not the risk at each one. These comparisons support feeding timing as an explanation; they do not exclude every interaction with decoder queue depth.
- These traces were explored after the fact, and events cluster within runs. They show an association, which the experiment below tested.

### The experiment

One change in a tracing build of Kodi 21.3: a keyframe offered less than 30 ms after the previous queued input is refused, and VideoPlayer offers it again. Nothing is reordered, no timestamp is changed, no decoded picture is held. Sixteen three-minute passes of the same scene, eight with the rule and eight without, in random order within blocks; all sixteen valid.

| | without the rule | with the rule |
|---|---|---|
| events | 20, in 8 of 8 passes | 0, in 0 of 8 passes |
| keyframe gap, shortest / median | 4.8 / 18.9 ms | 32.0 / 51.5 ms |
| renderer drops per pass | 4–6 | 4–5 |
| lead of releases over the display time, shortest / median | 32.9 / 58.2 ms | 34.0 / 58.2 ms |

- Exact one-sided randomization test within blocks: p = 1/1296.
- About two thirds of keyframes were held. 19 ms of hold was needed in the median; 39 ms was observed (103 ms at most), because the refused keyframe waits for VideoPlayer's next turn.

### The patch as tested since

`patches/0002-*` carries that rule and a bounded timestamp watch that counts detected anomalies without correcting anything, so a miss stays visible.

- **Device checks:** the completed gap-on captures logged zero timestamp events; the two gap-off controls logged 6 and 8. The original two stalled gap-on runs remain failed playback measurements; later clean follow-ups do not replace them. Pause, seek, stop and resume completed in both settings, although renderer-release errors and flush timeouts occurred in both.
- **Viewing:** 133,787 decoded frames in two completed sessions of ordinary viewing, zero events, longest hold 99 ms; the user reported no bounce or audio problem. These are aggregate session counters from logs collected 6 December 2026 at 13:55 UTC, not an independent per-frame recount. One session without a closing summary is excluded.
- **A caution about debug logging:** two debug-level passes stalled and re-synced. Kodi writes debug lines synchronously on the calling thread. The stalled runs had repeated 33–50 ms intervals around logging sites while measured decoder calls stayed fast, consistent with logging-related playback disturbance. Shorter slow windows also appeared with the rule off, without reproducing audio starvation. These logs do not directly measure storage-write latency or establish why those windows occurred. Debug logs can disturb the playback they describe; keep debug logging off for ordinary viewing.

### Kodi master

**December 9 update:** Longer alternating playback, filmed A/V-sync comparisons and final voluntary viewing are now complete. The results support a large reduction, not elimination: residual events and session-dependent feeding remain. See [detailed hardware testing](TESTING.md) for the separate capture results, methods and limitations. The short-run results below are retained as historical measurements.

The same 30 ms keyframe-gap rule was ported to Kodi `master` (asynchronous `MediaCodec` callback path) as a 30-line change in `DVDVideoCodecAndroidMediaCodec.{h,cpp}` using `DemuxPacket::m_keyFrame` directly—no bitstream parsing, no blocking sleep, and no changes to timestamps or decoded pictures. It activates only for Surface HEVC on `OMX.MTK.VIDEO.DECODER.HEVC` (prefix match, which also matches the `.secure` variant, though DRM playback was not tested) at known positive frame rates up to 30 fps, and resets its timing state in `Open()` and `Reset()`.

Master results below come from separately instrumented lab builds on the same Fire TV Stick 4K Max (2nd gen). The scene comparisons used 2160p HDR10 HEVC at 23.976 fps with AC3 passthrough; lifecycle checks also used a 1080p second title, and the exclusion checks used H.264 and 60 fps HEVC:

- **Keyframe flag equivalence:** On the 3-minute test scene (4,361 video packets), container `AV_PKT_FLAG_KEY` matched HEVC IRAP NAL units on 192 of 192 packet identities (zero missing or extra), and Kodi master's live `DemuxPacket::m_keyFrame` matched the same 192 identities on device. Demuxers or containers that do not provide accurate keyframe flags (such as `DVDDemuxClient` or mistagged streams) are not covered.
- **Randomized 16-run comparison (normal logging):** Run on the revision that differed from the final 30-line patch only by three redundant reset lines in `Dispose()`.

| | without the rule (8 runs) | with the rule (8 runs) |
|---|---|---|
| decoded outputs | 38,020 | 38,009 |
| timestamp events | 62 (4–13 per run) | 0 |
| dropped / skipped frames (end screen) | 0 / 5 | 0 / 3 |
| audio corrections / audio-stall messages | 7 / 0 | 5 / 0 |
| longest keyframe hold per run | — | 88.28–102.76 ms |

- **Per-frame debug recounts:** Four separate debug-logging captures (two off, two on) were independently recounted from per-frame logs and agreed with the session event counters; the keyframe flags also matched all 192 reference identities. As on 21.3, verbose debug logging disturbed playback (one rule-on debug run dropped 97 frames with 5 late-skip decisions; one rule-off debug run logged 3 late-skip decisions) and is not clean playback-cost evidence.
- **Final 30-line revision check:** A matched normal-logging scene pair on the final 30-line revision recorded 0 events across 4,793 outputs with the rule on (122 keyframes held, minimum keyframe input spacing 31.75 ms, longest hold 92.29 ms, 0 drops, 0 skips) versus 6 events across 4,753 outputs with the rule off (0 drops, 4 skips). These are session-level counters rather than a new debug per-frame recount.
- **Lifecycle and gate exclusions:** Pause/resume, four seeks, switching to a second title, and saved-position resume completed in both modes without audio-stall messages (on the final revision: 0 events across three sessions with the rule on, 1 event in the scene session with the rule off; on the preceding revision's lifecycle pairs, all 7 post-reset first inputs stayed unheld in both modes). Hardware Surface playback of 24 fps H.264 and 60 fps HEVC confirmed the rule stayed off with zero keyframes held.
- **Long seek-time holds and startup flush timeouts:** Holds up to 333–336 ms (preceding revision) and 378.54 ms (final revision) appeared during seek/lifecycle runs. The 333 ms hold contained a 324 ms gap in video-thread logging immediately after a decoded picture was returned, with only two refusals rather than a retry loop. Together with player-code inspection, this supports an output/render-buffer wait explanation, but is not direct stack profiling; 30 ms is a minimum input spacing, not an upper cap on hold time, and we have not shown that every long hold is harmless. Renderer-flush timeouts also appeared in both modes on the final revision (3 on, 1 off), all occurring 0.89–0.96 s after `Opening stream` at playback start. These normal-logging captures do not record individual input submissions, so they do not establish whether the timeout preceded the first queued input.

### Limits

- One device (Fire TV Stick 4K Max, 2nd gen), one firmware. Controlled runs on both 21.3 and `master` used one 23.976 fps HDR10 HEVC title.
- Timestamp evidence and limited viewing. Two filmed alternating A/V-sync comparisons found no repeatable switching-related shift within their scope; longer holds and other audio routes were not covered. Earlier steady scene/viewing holds reached about 100 ms; longer master playback reached 216.50 ms, a 21.3 debug pass about 240 ms, and a master seek/lifecycle test 379 ms. There is no hard cap on hold duration: retry scheduling can extend a hold. Pause-inclusive wall-clock durations are a separate quantity. Equal drop counts do not establish zero playback cost in general.
- Longer alternating captures and final voluntary viewing on instrumented builds over the final 30-line `master` revision are complete. Residual anomalies remain; see [TESTING.md](TESTING.md).
- The rule is off above 30 fps and when the frame rate is unknown (tested as excluded on 60 fps HEVC and 24 fps H.264; unknown frame rate and DRM `.secure` playback were not runtime-tested).
- 30 ms is the tested value; the traces put the edge near 20 ms. It was not tuned.
- Short input gaps are associated with the frequent anomaly pattern, but later residual events at longer gaps show this is not a universal necessary condition. The decoder’s internal mechanism and the variant reported on the 1st-gen device in issue #29675 remain untested or unresolved.
