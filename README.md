# kodi-mtk-hevc-workaround

An **unofficial** set of patches for Kodi 21.3 on Android, addressing a MediaTek HEVC decoder that sometimes shows a few frames out of order just before a keyframe (a short back-and-forth jerk). Alongside the original output-reordering workaround (`patches/0001-*`), a **keyframe-gap prevention patch (`patches/0002-*`) that avoids the feeding-timing trigger is now under test**; see [docs/FINDINGS.md](docs/FINDINGS.md#december-2026-what-sets-the-fault-off) and [docs/KEYFRAME-GAP.md](docs/KEYFRAME-GAP.md). The 30 ms keyframe-gap rule has also been ported to Kodi `master` and proposed upstream in Draft PR [xbmc/xbmc#31122](https://github.com/xbmc/xbmc/pull/31122) (see [docs/FINDINGS.md](docs/FINDINGS.md#kodi-master)).

This is not part of Kodi, it is not endorsed by Team Kodi, and why the decoder misbehaves is still unknown. `patches/0001-*` corrects the decoder's output after the fact; `patches/0002-*` avoids the observed trigger by holding keyframes back for a 30 ms gap (under test).

## Is this your problem?

All of these should hold:

- Kodi on Android, with video through MediaCodec **Surface** rendering (the default).
- The HEVC decoder in the log is `OMX.MTK.VIDEO.DECODER.HEVC`.
- You see brief back-and-forth jerks ("bounces") in HEVC video. They hit the same scenes, but not on every replay. Network buffering, refresh-rate switching and subtitles have been ruled out.
- A Kodi debug log with the video component shows the decoder's output timestamps jumping about 125 ms forward, then rising in steps of about 16 ms that never appear among the timestamps queued to the decoder. See [docs/HOW-IT-WORKS.md](docs/HOW-IT-WORKS.md). *(Note: on the tested Fire TV Stick 4K Max 2nd gen, debug logging writes on the calling thread and can itself stall playback during slow storage windows; keep debug logging off outside short diagnostic captures.)*

It was found and tested on a **Fire TV Stick 4K Max (2nd gen)** with 23.976 fps HDR10 HEVC. Nothing else has been tested; see [Limits of patch 0001](#limits-of-patch-0001).

## What patch 0001 does

- Kodi records every timestamp it queues to the decoder.
- If a frame comes out while earlier queued frames are still missing, Kodi holds that frame.
- The late frames arrive with invented labels. Kodi gives them their real timestamps back, in ascending order, then releases the held frame. On screen you get A B C D E again instead of A D B C E.
- Anything that does not match the observed pattern is passed on in the decoder's order, so a mismatch falls back to today's behaviour.

The workaround switches on only for that decoder with Surface output and plain HEVC. Dolby Vision content is left alone.

## Contents

| Path | What |
|---|---|
| `patches/0001-*.patch` | The output-reordering workaround, against Kodi `21.3-Omega` (`a3a448d26b8d560a65655dab2cd122994dc4e146`). Adds `MediaCodecOutputReorder.{h,cpp}` and updates `DVDVideoCodecAndroidMediaCodec.{h,cpp}` and `CMakeLists.txt`. |
| `patches/0002-*.patch` | **Under test:** keyframe-gap prevention patch, applying on top of `0001`. Adds `MediaCodecKeyframeGap.{h,cpp}`, exposes `GetNalLengthSize()` in `BitstreamConverter.h`, and integrates a 30 ms keyframe gap and observation-only event watch in `DVDVideoCodecAndroidMediaCodec.{h,cpp}`. |
| `scripts/prepare-source.sh` | Clones Kodi 21.3-Omega, checks the commit and applies `0001` by default (pass `--with-gap` to apply `0001` + `0002`). |
| `tests/` | Unit and replay tests for the reorder guard (57 checks) and, when `0002` is applied, the keyframe-gap rule, watch, offline debug recount (`recount_gap1_debug.py`), shifted captured fixtures, and negative controls. |
| `tools/extract_fixture.py` | Turns a Kodi debug log into a replay fixture. |
| `docs/` | [How it works](docs/HOW-IT-WORKS.md), [keyframe-gap switches & logs](docs/KEYFRAME-GAP.md), [building](docs/BUILD.md), [installing and rolling back](docs/INSTALL.md), [findings](docs/FINDINGS.md). |
| `experimental/` | An earlier measured experiment, not part of either patch: polling the decoder without waiting reduced timestamp-anomaly event counts in one randomized comparison, but did not eliminate the fault. See [experimental/README.md](experimental/README.md). |

## Quick start (source)

```sh
scripts/prepare-source.sh ../kodi-21.3-mtk            # default: 0001 reorder workaround only
# scripts/prepare-source.sh --with-gap ../kodi-21.3-mtk  # 0001 + 0002 prevention patch (under test)
tests/run-tests.sh ../kodi-21.3-mtk                   # reorder checks (+ keyframe-gap & recount if 0002 applied)
tests/run-controls.py ../kodi-21.3-mtk                # each negative control must fail
```

Then build the APK as described in [docs/BUILD.md](docs/BUILD.md), and read [docs/INSTALL.md](docs/INSTALL.md) **before** installing anything. A self-built Kodi cannot be installed over the official one, and moving your library needs care.

There are no prebuilt APKs here. You build and sign your own.

## Limits of patch 0001

- **Coverage:** one device family, one decoder and 23.976 fps content only.
  - Other frame rates, other MediaTek devices and other Fire OS versions are untested.
  - Dolby Vision is excluded. H.264 and other codecs never reach this code.
- **Bounds:** the thresholds come from captured cases.
  - One early frame ahead of at most 3 late frames.
  - Late labels are 12–20 ms apart.
  - The early frame comes at most 200 ms after the previous one.
  - A held frame expires on the next codec poll after more than 250 ms. This is not a timer-driven wall-clock guarantee while polling is paused.
  - It does not read keyframe flags or the bitstream.
- **Evidence:** the tests check the decision logic and the order in which frames are handed over. They do not exercise Android's MediaCodec, buffer ownership or the renderer. Those were only checked by reading the code and by watching real playback.
- **Draining:** at the end of a stream the held frame is handed over before Kodi drains the decoder. Kodi's own drain can still drop frames that are queued for display. This is not lossless end-of-stream rendering.
- **What was observed:** on the test device, the bouncing in the tested scene was gone, and the log showed 25 completed recoveries and no fallbacks. That is one person's viewing, not a full A/V-sync or every-title verification.
- **Scope:** Kodi 21.3 only. Porting to later releases is up to you.

## Background

[Kodi issue #29675](https://github.com/xbmc/xbmc/issues/29675) describes a similar symptom on another MediaTek Fire TV device and proposes swapping adjacent frames whose timestamps go backwards. That patch did not help here: the decoder's labels never go backwards, they only stop matching the frames. This patch takes a different approach and does not include that code.

## Why not prevent it instead?

With `0002`, the default changes to gap prevention plus observation only: the reorder guard is **off**. Unlike `0001`, the gap rule also includes Dolby Vision streams decoded as `video/hevc` by the gated decoder; that content is untested.

We now have a prevention patch **under test** in `patches/0002-*` ([docs/KEYFRAME-GAP.md](docs/KEYFRAME-GAP.md)). Re-reading the November comparison traces showed that on the test device (Fire TV Stick 4K Max 2nd gen, `OMX.MTK.VIDEO.DECODER.HEVC`, 23.976 fps HDR10 HEVC), the fault appeared only when Kodi queued a keyframe within about 20 ms of the preceding input — something Media3/ExoPlayer almost never did.

In a 16-pass within-block randomized comparison of the same three-minute scene, holding keyframes back until 30 ms after the preceding input removed the timestamp signature (20 events across 8/8 passes without the rule vs 0 across 8/8 passes with it, exact one-sided p = 1/1296), without reordering frames, altering timestamps, or holding decoded outputs. Ordinary viewing on the test device so far has logged zero events across 133,787 decoded frames in two completed sessions (logs collected 6 December 2026 at 13:55 UTC; aggregate session counters, not an independent per-frame recount; one session without an end summary excluded).

This avoids the trigger on the tested setup; why the decoder misbehaves is still unknown, and open limits remain: normal-viewing holds reached 99 ms (about 240 ms in one debug pass; no hard 100 ms cap), audio sync has not been measured, the rule is off above 30 fps and at unknown frame rates, other devices (including the 1st-gen Fire TV variant in issue #29675) are untested, and the patch targets Kodi 21.3 only (not yet ported to Kodi master's async path). Details: [docs/FINDINGS.md](docs/FINDINGS.md#december-2026-what-sets-the-fault-off).

## License

The patch modifies Kodi, which is licensed under GPL-2.0-or-later. Everything in this repository is distributed under the **GNU General Public License v2.0 or later**; see [LICENSE](LICENSE) and [NOTICE.md](NOTICE.md). If you distribute a binary built from it, the GPL requires you to offer the matching source, including this patch.
