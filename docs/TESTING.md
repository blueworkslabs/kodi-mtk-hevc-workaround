# Detailed hardware testing

One Fire TV Stick 4K Max (2nd gen), Android Release build, mainly 2160p HDR10 HEVC at 23.976 fps with AC3 passthrough. Counts below are timestamp-error clusters from separate lab instrumentation over PR revision `b526c965`, not physically counted picture jumps. Instrumentation is not included in the PR.

- Sixteen approximately three-minute scene runs in randomized blocks: 0 events in eight ON runs versus 62 in eight OFF runs; end-of-run dropped-frame counters were zero in both modes. The earlier scene-test build contained three redundant Dispose lines removed by PR revision `b526c965`; a separate pair on PR revision `b526c965` recorded 0 versus 6.
- Film playback alternating ON/OFF every 180 seconds: Sample A, full film, **1 / 102** (5,468 / 5,308 keyframes); Sample B, approximately 2h06m, **0 / 153**; 36-minute excerpts of Sample C **2 / 23**, Sample D **0 / 31**, and Sample E **0 / 1**. Sample A’s source/window reconciliation is complete; Sample B’s interrupted tail remains partial and the three excerpts await source/boundary reconciliation. Windows cover different scenes, so these are descriptive comparisons, not a pooled causal estimate.
- A final set of 36-minute captures with revised lab instrumentation recorded Sample A **1 / 0**, Sample F **0 / 19**, and Sample G **1 / 9** (ON / OFF). Sample F started OFF; the others started ON. These are separate descriptive captures, not pooled with the earlier results.
- Baseline behaviour varies between playback sessions. In the Sample E capture, the player already left at least 30 ms before most keyframes; the workaround acted on about 5%. In the same opening 36 minutes of Sample A, it acted on about 45% of ON keyframes in the earlier playback but about 5% in the final playback; OFF events fell from 27 to 0. Low baseline counts therefore should not be treated as an intrinsic property of a film. What changes the feeding pattern remains unknown.
- Not eliminated: residual events occur at keyframe gaps above 30 ms, including five in a separate approximately 100-minute always-ON session. Their cause remains unknown.
- Earlier scoped pause/resume, four seeks, another title and saved-resume tests completed in both modes. H.264 and 60 fps HEVC hardware playback were confirmed excluded. Startup renderer-flush timeouts occurred in both modes.
- Maximum hold reached **216.50 ms during film playback**, and **379 ms in earlier lifecycle testing**. The 30 ms input spacing is not a hold-duration cap: retries also depend on existing output/render-buffer waits.
- A/V sync: two complete approximately 60 fps flash-and-beep recordings, alternating every 17 seconds with opposite starting modes and TV-speaker AC3 passthrough. Each had 90 marker pairs, including 64 predefined steady-window pairs. ON-minus-OFF shifts were +0.69 and +0.03 ms; no repeatable switching-related shift was detected. These are not sub-millisecond accuracy bounds. Recorded holds reached 68 ms; longer film/seek holds, other audio routes and latency persisting through OFF windows were not covered.
- Other devices and DRM playback remain untested; `.secure` matches the prefix, `c2.mtk.*` does not. Demuxers without accurate keyframe flags will not benefit.

## Final voluntary viewing

A final always-ON viewing check covered Samples F and A, including seeking and pause/resume. The player reported no visible or audible issues. The observer recorded zero events across 670 and 1,148 keyframes respectively (1,818 total), with 335 and 339 keyframes held. Input failures, invalid timestamps, coverage losses and logging failures were zero. This was roughly 27 minutes of decoded output, not uninterrupted exposure or whole-film coverage; it does not override the residual events in earlier sessions.

## Interpretation and reproducibility

Sample labels are stable across the rows above. Media titles, filenames, library paths, server addresses and raw viewing logs are intentionally not published. No media assets are distributed. These results describe the tested device and sessions, not a population-wide failure rate.

The observer counts timestamp-error clusters, not physical picture jumps. Alternating windows contain different scenes; source reconciliation, interrupted endpoints and reset-affected captures retain their stated limits. The earlier reset-affected captures of Samples F and G are not pooled into the clean comparisons. Revised observer captures are also kept separate.

Pause-inclusive wall-clock hold durations are not active-blocking durations: a pending hold can span a user pause without repeated packet offers. The final viewing includes such a pause and is not included in the playback/seek hold maxima quoted above. Startup/seek renderer warnings and resume-time HTTP reconnect warnings were retained in the private diagnostics; this is not a claim that the logs contain no warnings or errors.

## Earlier threshold investigation

A retrospective analysis of 79 Kodi 21.3 runs (6,867 keyframes) associated 167 timestamp-error clusters with keyframes; all associated gaps were below 19 ms. The 30 ms threshold provides margin above that observed range, not a proven universal hardware threshold. Later longer tests also recorded residual events at gaps above 30 ms; the earlier short-gap association is not a universal necessary condition.
