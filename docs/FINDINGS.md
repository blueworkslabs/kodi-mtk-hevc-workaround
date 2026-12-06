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

### Limits

- One device (Fire TV Stick 4K Max, 2nd gen), one firmware. The controlled runs used one 23.976 fps HDR10 HEVC title.
- Timestamp evidence and one person's viewing. Audio sync was not measured. Observed holds reached 99 ms in ordinary viewing, 103 ms in the randomized experiment, and about 240 ms in one later debug pass. There is no hard 100 ms cap: retry scheduling can extend the hold. These are not measurements of added end-to-end A/V delay. The randomized experiment had equal total renderer drops in both arms; that does not establish zero cost in general.
- The rule is off above 30 fps and when the frame rate is unknown. Nothing was tested there.
- 30 ms is the tested value; the traces put the edge near 20 ms. It was not tuned.
- Kodi 21.3 only. Not ported to master.
- We know what sets the fault off, not why the decoder then emits its pending pictures in the wrong order. The variant reported on the 1st-gen device in issue #29675 is untested.
