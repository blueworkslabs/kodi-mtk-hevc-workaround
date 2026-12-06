// SPDX-License-Identifier: GPL-2.0-or-later
#include "MediaCodecKeyframeGap.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace
{
int g_checks = 0;
int g_failed = 0;

#define CHECK(cond, msg)                                                           \
  do                                                                               \
  {                                                                                \
    ++g_checks;                                                                    \
    if (!(cond))                                                                   \
    {                                                                              \
      ++g_failed;                                                                  \
      std::cerr << "FAIL [" << __LINE__ << "]: " << (msg) << "\n";                 \
    }                                                                              \
  } while (0)

std::string WriteTempFile(const std::string& dir, const std::string& name, const std::string& body)
{
  const std::string path = dir + "/" + name;
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << body;
  out.close();
  return path;
}

void TestOptionsParsing(const std::string& tmpDir)
{
  // Missing file -> Config A default (gap_us=30000, guard=watch)
  {
    const auto opt = CMediaCodecKeyframeGap::LoadOptions(tmpDir + "/does-not-exist.conf");
    CHECK(opt.gapUs == 30000, "missing file default gapUs == 30000");
    CHECK(opt.guard == CMediaCodecKeyframeGap::GuardMode::WATCH, "missing file default guard == watch");
    CHECK(std::string(CMediaCodecKeyframeGap::ModeName(opt)) == "A", "default mode == A");
  }
  // Config B
  {
    const auto p = WriteTempFile(tmpDir, "b.conf", "# Config B\ngap_us = 0\nguard = correct\n");
    const auto opt = CMediaCodecKeyframeGap::LoadOptions(p);
    CHECK(opt.gapUs == 0, "Config B gapUs == 0");
    CHECK(opt.guard == CMediaCodecKeyframeGap::GuardMode::CORRECT, "Config B guard == correct");
    CHECK(std::string(CMediaCodecKeyframeGap::ModeName(opt)) == "B", "Config B mode == B");
  }
  // Config C
  {
    const auto p = WriteTempFile(tmpDir, "c.conf", "gap_us=0 # off\nguard=watch\n");
    const auto opt = CMediaCodecKeyframeGap::LoadOptions(p);
    CHECK(opt.gapUs == 0, "Config C gapUs == 0");
    CHECK(opt.guard == CMediaCodecKeyframeGap::GuardMode::WATCH, "Config C guard == watch");
    CHECK(std::string(CMediaCodecKeyframeGap::ModeName(opt)) == "C", "Config C mode == C");
  }
  // Custom & clamping
  {
    const auto p = WriteTempFile(tmpDir, "custom.conf", "gap_us=99999999\nguard=bogus\n");
    const auto opt = CMediaCodecKeyframeGap::LoadOptions(p);
    CHECK(opt.gapUs == CMediaCodecKeyframeGap::MAX_GAP_US, "gapUs clamped to MAX_GAP_US");
    CHECK(opt.guard == CMediaCodecKeyframeGap::GuardMode::WATCH, "invalid guard keeps watch");
    CHECK(std::string(CMediaCodecKeyframeGap::ModeName(opt)) == "custom", "custom mode");
  }
  // Negative gap_us -> 0
  {
    const auto p = WriteTempFile(tmpDir, "neg.conf", "gap_us=-500\n");
    const auto opt = CMediaCodecKeyframeGap::LoadOptions(p);
    CHECK(opt.gapUs == 0, "negative gapUs clamped to 0");
  }
}

void TestGatingAndExactFpsBoundary()
{
  // Exact rational <= 30 fps boundary
  CHECK(CMediaCodecKeyframeGap::IsRateAtMost30Fps(24000, 1001), "23.976 <= 30");
  CHECK(CMediaCodecKeyframeGap::IsRateAtMost30Fps(24, 1), "24 <= 30");
  CHECK(CMediaCodecKeyframeGap::IsRateAtMost30Fps(25, 1), "25 <= 30");
  CHECK(CMediaCodecKeyframeGap::IsRateAtMost30Fps(30000, 1001), "29.97 <= 30");
  CHECK(CMediaCodecKeyframeGap::IsRateAtMost30Fps(30, 1), "30/1 <= 30");
  CHECK(CMediaCodecKeyframeGap::IsRateAtMost30Fps(60, 2), "60/2 <= 30");
  CHECK(!CMediaCodecKeyframeGap::IsRateAtMost30Fps(30001, 1000), "30.001 > 30");
  CHECK(!CMediaCodecKeyframeGap::IsRateAtMost30Fps(50, 1), "50 > 30");
  CHECK(!CMediaCodecKeyframeGap::IsRateAtMost30Fps(60000, 1001), "59.94 > 30");
  CHECK(!CMediaCodecKeyframeGap::IsRateAtMost30Fps(60, 1), "60 > 30");
  CHECK(!CMediaCodecKeyframeGap::IsRateAtMost30Fps(0, 0), "0/0 invalid");
  CHECK(!CMediaCodecKeyframeGap::IsRateAtMost30Fps(24, 0), "24/0 invalid");
  CHECK(!CMediaCodecKeyframeGap::IsRateAtMost30Fps(-24, 1), "-24/1 invalid");

  CMediaCodecKeyframeGap::Options optA{30000, CMediaCodecKeyframeGap::GuardMode::WATCH};
  CMediaCodecKeyframeGap::Options optC{0, CMediaCodecKeyframeGap::GuardMode::WATCH};

  // Active MTK HEVC surface 23.976 (including Dolby Vision)
  {
    CMediaCodecKeyframeGap g;
    g.Configure(optA, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, true, 3840, 2160, "s1");
    CHECK(g.IsGapActive() && g.IsWatchActive(), "DV MTK HEVC 23.976 gap+watch active");
    CHECK(g.GetEffectiveGapUs() == 30000, "effective gap 30000");
    CHECK(g.GetGateReason() == "active", "gate_reason == active");
  }
  // Exact 30.000 fps active
  {
    CMediaCodecKeyframeGap g;
    g.Configure(optA, "OMX.MTK.VIDEO.DECODER.HEVC.secure", "video/hevc", true, 30, 1, false, 1920, 1080, "s2");
    CHECK(g.IsGapActive() && g.IsWatchActive(), "30/1 exact active");
    CHECK(g.GetGateReason() == "active", "30/1 gate_reason == active");
  }
  // 30.001 fps bypassed (gap off, watch stays on!)
  {
    CMediaCodecKeyframeGap g;
    g.Configure(optA, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 30001, 1000, false, 3840, 2160, "s3");
    CHECK(!g.IsGapActive() && g.IsWatchActive(), "30.001 fps gap off, watch on");
    CHECK(g.GetEffectiveGapUs() == 0, "high_fps effGap 0");
    CHECK(g.GetGateReason() == "high_fps", "gate_reason == high_fps");
  }
  // 59.94 fps bypassed (gap off, watch stays on!)
  {
    CMediaCodecKeyframeGap g;
    g.Configure(optA, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 60000, 1001, false, 3840, 2160, "s4");
    CHECK(!g.IsGapActive() && g.IsWatchActive(), "59.94 fps gap off, watch on");
    CHECK(g.GetGateReason() == "high_fps", "59.94 gate_reason == high_fps");
  }
  // Unknown/invalid FPS -> gap disabled conservatively, watch retained!
  {
    CMediaCodecKeyframeGap g;
    g.Configure(optA, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 0, 0, false, 3840, 2160, "s5");
    CHECK(!g.IsGapActive() && g.IsWatchActive(), "unknown_fps gap off, watch on");
    CHECK(g.GetEffectiveGapUs() == 0, "unknown_fps effGap 0");
    CHECK(g.GetGateReason() == "unknown_fps", "gate_reason == unknown_fps");
  }
  // Config C -> gap_disabled_config, watch retained
  {
    CMediaCodecKeyframeGap g;
    g.Configure(optC, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "s6");
    CHECK(!g.IsGapActive() && g.IsWatchActive(), "Config C gap off, watch on");
    CHECK(g.GetGateReason() == "gap_disabled_config", "gate_reason == gap_disabled_config");
  }
  // Non-surface, non-HEVC, non-MTK -> both off with explicit reason
  {
    CMediaCodecKeyframeGap g1, g2, g3;
    g1.Configure(optA, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", false, 24000, 1001, false, 3840, 2160, "s7");
    g2.Configure(optA, "OMX.MTK.VIDEO.DECODER.AVC", "video/avc", true, 24000, 1001, false, 1920, 1080, "s8");
    g3.Configure(optA, "c2.android.hevc.decoder", "video/hevc", true, 24000, 1001, false, 3840, 2160, "s9");
    CHECK(!g1.IsGapActive() && !g1.IsWatchActive() && g1.GetGateReason() == "no_surface", "no_surface gate");
    CHECK(!g2.IsGapActive() && !g2.IsWatchActive() && g2.GetGateReason() == "non_hevc", "non_hevc gate");
    CHECK(!g3.IsGapActive() && !g3.IsWatchActive() && g3.GetGateReason() == "non_mtk_decoder", "non_mtk_decoder gate");
  }
  // UpdateStreamInfo (Reconfigure) updates gating dynamically
  {
    CMediaCodecKeyframeGap g;
    g.Configure(optA, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "s10");
    CHECK(g.IsGapActive() && g.GetGateReason() == "active", "initial active");
    g.UpdateStreamInfo(60000, 1001, 3840, 2160);
    CHECK(!g.IsGapActive() && g.IsWatchActive() && g.GetGateReason() == "high_fps", "reconfigure to high_fps");
    g.UpdateStreamInfo(24000, 1001, 3840, 2160);
    CHECK(g.IsGapActive() && g.GetGateReason() == "active", "reconfigure back to active");
  }
}

void TestKeyframeHoldAndTiming()
{
  CMediaCodecKeyframeGap g;
  CMediaCodecKeyframeGap::Options opt{30000, CMediaCodecKeyframeGap::GuardMode::WATCH};
  g.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "hold1");

  const int64_t MS = 1000000LL;
  // First keyframe in epoch: no prior picture -> NOT held
  CHECK(!g.ShouldHoldKeyframe(true, 100 * MS), "first keyframe not held");
  auto q1 = g.OnPictureInputQueued(100 * MS, 101 * MS, 1000000, true, true, 19);
  CHECK(q1.active && q1.gapEnterNs == -1 && q1.holdNs == 0, "first kf gapEnter=-1 hold=0");

  // Non-keyframe 5 ms after prior return -> never held
  CHECK(!g.ShouldHoldKeyframe(false, 106 * MS), "non-keyframe never held");
  auto q2 = g.OnPictureInputQueued(106 * MS, 107 * MS, 1041708, true, false, 0);
  CHECK(q2.active && q2.prevReturnNs == 101 * MS && q2.gapEnterNs == 5 * MS, "non-kf gapEnter=5ms");

  // Keyframe arrives 10 ms after q2 return (107 ms -> 117 ms) -> HELD!
  CHECK(g.ShouldHoldKeyframe(true, 117 * MS), "kf at 10ms held (deferral 1)");
  CHECK(g.ShouldHoldKeyframe(true, 130 * MS), "kf at 23ms held (deferral 2)");
  CHECK(g.ShouldHoldKeyframe(true, 136 * MS), "kf at 29ms held (deferral 3)");
  // At 137 ms (30.0 ms after q2 return 107 ms) -> RELEASED!
  CHECK(!g.ShouldHoldKeyframe(true, 137 * MS), "kf at 30ms released");
  // Actual queueInputBuffer enters at 138 ms, returns at 139 ms
  auto q3 = g.OnPictureInputQueued(138 * MS, 139 * MS, 1083416, true, true, 20);
  CHECK(q3.prevReturnNs == 107 * MS, "prevReturnNs == 107ms");
  CHECK(q3.gapEnterNs == 31 * MS, "gapEnterNs == enterNs - prevReturnNs == 31ms");
  CHECK(q3.firstDeferNs == 117 * MS, "firstDeferNs == 117ms");
  CHECK(q3.holdNs == 21 * MS, "holdNs == enterNs(138ms) - firstDeferNs(117ms) == 21ms");
  CHECK(q3.deferrals == 3, "deferrals == 3");

  // Failed queueInputBuffer must NOT advance lastInputNs (stays 139 ms) and must cancel pending hold
  CHECK(g.ShouldHoldKeyframe(true, 145 * MS), "kf at 6ms held");
  g.OnPictureInputFailed();
  CHECK(g.GetStats().inputQueueFailures == 1, "inputQueueFailures == 1");
  CHECK(g.GetStats().cancelledHolds == 1, "cancelledHolds == 1");
  // Still relative to 139 ms: at 160 ms (21 ms elapsed) should still hold!
  CHECK(g.ShouldHoldKeyframe(true, 160 * MS), "failed queue did not advance lastInputNs");
  CHECK(!g.ShouldHoldKeyframe(true, 170 * MS), "at 31ms after 139ms released");
  auto q4 = g.OnPictureInputQueued(170 * MS, 171 * MS, 1125124, true, true, 21);
  CHECK(q4.gapEnterNs == 31 * MS, "gapEnterNs measured from 139ms");
  CHECK(q4.holdNs == 10 * MS, "holdNs measured from new firstDeferNs 160ms");

  // Stats check
  const auto& st = g.GetStats();
  CHECK(st.keyframes == 3, "3 keyframes queued");
  CHECK(st.keyframesHeld == 3, "3 keyframe holds started (1 cancelled + 2 completed)");
  CHECK(st.minGapEnterNs == 31 * MS, "minGapEnterNs == 31ms");
  CHECK(st.minGapReturnNs == 32 * MS, "minGapReturnNs == 32ms");
  CHECK(st.maxHoldNs == 21 * MS, "maxHoldNs == 21ms");

  // R3(1): negative elapsed-time bypass (backwards clock) must NOT hold
  {
    CMediaCodecKeyframeGap b;
    b.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "r3_clk");
    b.OnPictureInputQueued(100 * MS, 101 * MS, 1000, true, false, 0);
    CHECK(!b.ShouldHoldKeyframe(true, 100 * MS), "R3 backwards clock returns hold=false");
    CHECK(b.GetStats().keyframesHeld == 0 && b.GetStats().deferrals == 0, "R3 backwards clock no hold counted");
  }

  // R3(2): non-keyframe arrival after pending hold cancels hold and emits kf_cancel
  {
    CMediaCodecKeyframeGap n;
    n.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "r3_nonkf");
    n.OnPictureInputQueued(100 * MS, 101 * MS, 1000, true, false, 0);
    CHECK(n.ShouldHoldKeyframe(true, 110 * MS), "pending kf hold starts");
    CMediaCodecKeyframeGap::HoldCancelDebugRecord cre;
    CHECK(!n.ShouldHoldKeyframe(false, 115 * MS, &cre), "non-kf not held");
    CHECK(cre.active && std::string(cre.reason) == "non_keyframe" &&
              cre.firstDeferNs == 110 * MS && cre.cancelNs == 115 * MS &&
              cre.elapsedNs == 5 * MS && cre.deferrals == 1,
          "non-kf cancel record exact");
    auto nq = n.OnPictureInputQueued(120 * MS, 121 * MS, 2000, true, false, 0);
    CHECK(nq.holdNs == 0 && nq.firstDeferNs == 0 && nq.deferrals == 0, "next non-kf inherits zero hold state");
    CHECK(n.GetStats().cancelledHolds == 1 && n.GetStats().keyframesHeld == 1, "cancelledHolds == 1");
  }

  // R2: explicit cancel records on queue_fail, reset, and dispose
  {
    CMediaCodecKeyframeGap c;
    c.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "r2_cancels");
    c.OnPictureInputQueued(100 * MS, 101 * MS, 1000, true, false, 0);
    CHECK(c.ShouldHoldKeyframe(true, 110 * MS), "hold before queue_fail");
    CMediaCodecKeyframeGap::HoldCancelDebugRecord cf;
    c.OnPictureInputFailed(112 * MS, &cf);
    CHECK(cf.active && std::string(cf.reason) == "queue_fail" && cf.elapsedNs == 2 * MS && cf.deferrals == 1,
          "queue_fail cancel record exact");

    CHECK(c.ShouldHoldKeyframe(true, 114 * MS), "hold before reset (1)");
    CHECK(c.ShouldHoldKeyframe(true, 118 * MS), "hold before reset (2)");
    CMediaCodecKeyframeGap::HoldCancelDebugRecord cr;
    c.Reset(120 * MS, &cr);
    CHECK(cr.active && cr.epoch == 1 && std::string(cr.reason) == "reset" &&
              cr.firstDeferNs == 114 * MS && cr.elapsedNs == 6 * MS && cr.deferrals == 2,
          "reset cancel record exact with pre-reset epoch");

    c.OnPictureInputQueued(200 * MS, 201 * MS, 5000, true, false, 0);
    CHECK(c.ShouldHoldKeyframe(true, 210 * MS), "hold before dispose");
    CMediaCodecKeyframeGap::HoldCancelDebugRecord cd;
    c.Finish(215 * MS, &cd);
    CHECK(cd.active && cd.epoch == 2 && std::string(cd.reason) == "dispose" &&
              cd.firstDeferNs == 210 * MS && cd.elapsedNs == 5 * MS && cd.deferrals == 1,
          "dispose cancel record exact");
    CHECK(c.GetStats().cancelledHolds == 3 && c.GetStats().keyframesHeld == 3 && c.GetStats().deferrals == 4,
          "all 3 cancel paths counted accurately");
  }
}

void TestNalClassifier()
{
  using K = CMediaCodecKeyframeGap::CodecKind;
  // HEVC lengthSize=4: AUD(35) + VPS(32) + SPS(33) + PPS(34) + IDR_N_LP(20)
  const uint8_t hevcLen4Idr[] = {
      0, 0, 0, 2, (35 << 1), 1,
      0, 0, 0, 2, (32 << 1), 1,
      0, 0, 0, 2, (33 << 1), 1,
      0, 0, 0, 2, (34 << 1), 1,
      0, 0, 0, 3, (20 << 1), 1, 0xAA,
  };
  auto r1 = CMediaCodecKeyframeGap::InspectPacketNal(K::HEVC, hevcLen4Idr, sizeof(hevcLen4Idr), 4);
  CHECK(r1.hasVcl && r1.isKeyframe && r1.keyframeNalType == 20, "HEVC len4 IDR_N_LP(20)");

  // HEVC Annex-B CRA_NUT(21) and BLA_W_LP(16)
  const uint8_t hevcAnnexBCra[] = {0, 0, 0, 1, (21 << 1), 1, 0x55};
  auto r2 = CMediaCodecKeyframeGap::InspectPacketNal(K::HEVC, hevcAnnexBCra, sizeof(hevcAnnexBCra), 0);
  CHECK(r2.hasVcl && r2.isKeyframe && r2.keyframeNalType == 21, "HEVC Annex-B CRA(21)");

  const uint8_t hevcAnnexBBla[] = {0, 0, 1, (16 << 1), 1, 0x55};
  auto r3 = CMediaCodecKeyframeGap::InspectPacketNal(K::HEVC, hevcAnnexBBla, sizeof(hevcAnnexBBla), 0);
  CHECK(r3.hasVcl && r3.isKeyframe && r3.keyframeNalType == 16, "HEVC Annex-B BLA(16)");

  // HEVC non-IRAP TRAIL_R(1)
  const uint8_t hevcTrail[] = {0, 0, 0, 3, (1 << 1), 1, 0x77};
  auto r4 = CMediaCodecKeyframeGap::InspectPacketNal(K::HEVC, hevcTrail, sizeof(hevcTrail), 4);
  CHECK(r4.hasVcl && !r4.isKeyframe, "HEVC TRAIL_R is VCL non-keyframe");

  // HEVC config-only (SPS+PPS) -> hasVcl == false
  const uint8_t hevcCfgOnly[] = {0, 0, 0, 2, (33 << 1), 1, 0, 0, 0, 2, (34 << 1), 1};
  auto r5 = CMediaCodecKeyframeGap::InspectPacketNal(K::HEVC, hevcCfgOnly, sizeof(hevcCfgOnly), 4);
  CHECK(!r5.hasVcl && !r5.isKeyframe, "HEVC config-only hasVcl=false");

  // AVC IDR(5) and non-IDR(1)
  const uint8_t avcIdr[] = {0, 0, 0, 1, 0x65, 0x88};
  auto r6 = CMediaCodecKeyframeGap::InspectPacketNal(K::AVC, avcIdr, sizeof(avcIdr), 0);
  CHECK(r6.hasVcl && r6.isKeyframe && r6.keyframeNalType == 5, "AVC IDR(5)");

  const uint8_t avcNonIdr[] = {0, 0, 0, 2, 0x41, 0x99};
  auto r7 = CMediaCodecKeyframeGap::InspectPacketNal(K::AVC, avcNonIdr, sizeof(avcNonIdr), 4);
  CHECK(r7.hasVcl && !r7.isKeyframe, "AVC non-IDR(1)");
}

void TestWatcherUnitEdgeCases()
{
  CMediaCodecKeyframeGap::Options opt{0, CMediaCodecKeyframeGap::GuardMode::WATCH};
  const int64_t MS = 1000000LL;

  // 1. Exact, near, invented, descending (real queued PTS), duplicates, epoch reset
  {
    CMediaCodecKeyframeGap g;
    g.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "w1");

    g.OnPictureInputQueued(10 * MS, 11 * MS, 1000000, true, true, 19);
    g.OnPictureInputQueued(20 * MS, 21 * MS, 1041708, true, false, 0);
    g.OnPictureInputQueued(30 * MS, 31 * MS, 1041708, true, false, 0); // duplicate PTS
    g.OnPictureInputQueued(40 * MS, 41 * MS, 1083416, true, false, 0);
    g.OnPictureInputQueued(50 * MS, 51 * MS, 1125124, true, false, 0);

    auto o1 = g.OnPictureOutput(1000002); // within <= 2 us -> NORMAL
    CHECK(o1.dbg.cls == CMediaCodecKeyframeGap::OutputClass::NORMAL && !o1.dbg.descending, "within 2us normal");

    auto o2 = g.OnPictureOutput(1041750); // +42 us -> NEAR
    CHECK(o2.dbg.cls == CMediaCodecKeyframeGap::OutputClass::NEAR, "42us diff is NEAR");

    auto o3 = g.OnPictureOutput(1041708); // duplicate PTS (exact), descending vs 1041750
    CHECK(o3.dbg.cls == CMediaCodecKeyframeGap::OutputClass::NORMAL && o3.dbg.descending,
          "dup PTS is NORMAL + descending");

    auto o4 = g.OnPictureOutput(1099416); // +16000 us -> INVENTED (grouped into same event <0.5s)
    CHECK(o4.dbg.cls == CMediaCodecKeyframeGap::OutputClass::INVENTED, "invented +16ms");

    auto o5 = g.OnPictureOutput(1125124); // NORMAL
    CHECK(o5.dbg.cls == CMediaCodecKeyframeGap::OutputClass::NORMAL && !o5.closedEvent.has_value(),
          "still <0.5s from event");

    // Reset (seek backward to 100000 us) must flush open event & NOT create fake descending event!
    auto flushed = g.Reset();
    CHECK(flushed.has_value() && flushed->eventNumber == 1 && flushed->labels.size() == 2,
          "Reset flushes open event with 2 labels");
    CHECK(g.GetEpoch() == 2, "epoch incremented to 2");

    g.OnPictureInputQueued(200 * MS, 201 * MS, 100000, true, true, 19);
    auto o6 = g.OnPictureOutput(100000);
    CHECK(o6.dbg.cls == CMediaCodecKeyframeGap::OutputClass::NORMAL && !o6.dbg.descending,
          "backward seek after Reset is NOT descending");
    CHECK(g.GetStats().events == 1 && g.GetStats().invented == 1 && g.GetStats().descending == 1 &&
              g.GetStats().near == 1 && g.GetStats().lostCoverage == 0,
          "watcher counts exact");
  }

  // 2. Ledger overflow -> LOST_COVERAGE, NEVER silently misclassified as invented!
  {
    CMediaCodecKeyframeGap g;
    g.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "w_ovf");
    for (size_t i = 0; i < CMediaCodecKeyframeGap::MAX_WATCH_LEDGER + 20; ++i)
    {
      g.OnPictureInputQueued(static_cast<int64_t>(i + 1) * MS,
                             static_cast<int64_t>(i + 1) * MS + 1000,
                             static_cast<int64_t>(i) * 41708, true, (i % 24 == 0), 0);
    }
    CHECK(g.GetStats().ledgerEvictions == 20, "20 unmatched ledger evictions recorded");
    // Output an evicted early frame (i=5 -> pts = 5 * 41708)
    auto oEvicted = g.OnPictureOutput(5 * 41708);
    CHECK(oEvicted.dbg.cls == CMediaCodecKeyframeGap::OutputClass::LOST_COVERAGE,
          "evicted PTS classified as LOST_COVERAGE, NOT invented");
    CHECK(g.GetStats().invented == 0 && g.GetStats().lostCoverage == 1 && g.GetStats().events == 0,
          "overflow does not fabricate invented event");
  }

  // 3. Invalid input PTS & invalid output PTS accounting
  {
    CMediaCodecKeyframeGap g;
    g.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "w_invpts");
    g.OnPictureInputQueued(10 * MS, 11 * MS, 0, false, true, 19);
    CHECK(g.GetStats().invalidInputPts == 1, "invalidInputPts == 1");
    auto o = g.OnPictureOutput(999999);
    CHECK(o.dbg.cls == CMediaCodecKeyframeGap::OutputClass::LOST_COVERAGE,
          "unmatched output after invalid input PTS -> LOST_COVERAGE");
    CHECK(g.GetStats().invented == 0 && g.GetStats().lostCoverage == 1, "no fake invented from invalid input PTS");
    g.OnInvalidOutputPts();
    CHECK(g.GetStats().invalidOutputPts == 1, "invalidOutputPts == 1");
  }

  // 4. Long-film boundedness (200,000 frames ~2.3 hours at 24 fps, 4-frame reorder depth)
  {
    CMediaCodecKeyframeGap g;
    g.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "w_long");
    const int64_t total = 200000;
    const int64_t depth = 4;
    for (int64_t i = 0; i < total; ++i)
    {
      g.OnPictureInputQueued(i * 40 * MS, i * 40 * MS + 1000, i * 41708, true, (i % 24 == 0), 0);
      if (i >= depth)
      {
        auto res = g.OnPictureOutput((i - depth) * 41708);
        assert(res.dbg.cls == CMediaCodecKeyframeGap::OutputClass::NORMAL);
      }
    }
    for (int64_t i = total - depth; i < total; ++i)
      g.OnPictureOutput(i * 41708);
    CHECK(g.GetStats().outputs == total, "200k outputs monitored");
    CHECK(g.GetStats().ledgerEvictions == 0, "zero unmatched evictions over 2.3h film");
    CHECK(g.GetStats().lostCoverage == 0 && g.GetStats().invented == 0 && g.GetStats().events == 0,
          "clean 2.3h film");
  }

  // 5. Event label cap (MAX_EVENT_LABELS = 64) bounds memory under pathological burst
  {
    CMediaCodecKeyframeGap g;
    g.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "w_cap");
    for (int i = 0; i < 100; ++i)
      g.OnPictureOutput(1000000 + i * 2000); // all invented, 2 ms apart (<0.5s)
    auto ev = g.Finish();
    CHECK(ev.has_value(), "pathological event flushed");
    CHECK(ev->labels.size() == CMediaCodecKeyframeGap::MAX_EVENT_LABELS, "labels capped at 64");
    CHECK(ev->truncatedLabels == 36, "truncatedLabels == 36");
  }
}

void TestLogRotationAndFailure(const std::string& tmpDir)
{
  const std::string logPath = tmpDir + "/mtkgap-playbacks.log";
  ::unlink(logPath.c_str());

  const std::string line1 = "kind=session_start sid=s1 utc=2026-01-01T00:00:00Z mode=A";
  const std::string line2 = "kind=session_end sid=s1 outputs=100 events=0";
  const std::string line3 = "kind=session_start sid=s2 utc=2026-01-01T00:05:00Z mode=A";

  CHECK(CMediaCodecKeyframeGap::AppendPlaybackSummary(logPath, line1, 80), "append line1");
  CHECK(CMediaCodecKeyframeGap::AppendPlaybackSummary(logPath, line2, 80), "append line2");
  // Now size > 80 bytes -> next append rotates old file cleanly without losing data!
  CHECK(CMediaCodecKeyframeGap::AppendPlaybackSummary(logPath, line3, 80), "append line3 triggers rotation");

  std::ifstream cur(logPath);
  std::string curLine;
  std::getline(cur, curLine);
  CHECK(curLine == line3, "active log contains post-rotation line3");

  // Unwritable directory returns false (no silent failure)
  CHECK(!CMediaCodecKeyframeGap::AppendPlaybackSummary(tmpDir + "/no-such-dir/log.txt", line1),
        "unwritable path returns false");
}

struct ReplayCounts
{
  int64_t inputs = 0;
  int64_t outputs = 0;
  int64_t invented = 0;
  int64_t descending = 0;
  int64_t events = 0;
  int64_t lostCoverage = 0;
  int64_t ledgerEvictions = 0;
};

ReplayCounts ReplayPublicFixture(const std::string& path,
                                 const std::string& emitDbgPath = "")
{
  std::ifstream in(path);
  CHECK(in.is_open(), "open public fixture: " + path);
  std::ofstream dbg;
  if (!emitDbgPath.empty())
  {
    dbg.open(emitDbgPath, std::ios::trunc);
    CHECK(dbg.is_open(), "open fixture debug log: " + emitDbgPath);
  }

  CMediaCodecKeyframeGap g;
  CMediaCodecKeyframeGap::Options opt{0, CMediaCodecKeyframeGap::GuardMode::WATCH};
  g.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "fix");
  if (dbg.is_open())
  {
    dbg << "info: " << g.FormatOpenLine() << "\n";
    dbg << "debug: " << g.FormatDebugEpochLine("open") << "\n";
  }

  int64_t monoNs = 100000000LL;
  std::string line;
  while (std::getline(in, line))
  {
    if (line.empty() || line[0] == '#')
      continue;
    std::istringstream ss(line);
    int64_t tsMs = 0;
    std::string op;
    if (!(ss >> tsMs >> op))
      continue;
    if (op == "X" || op == "R")
    {
      if (auto ev = g.Reset(); ev && dbg.is_open())
        dbg << "info: " << g.FormatEventLine(*ev, 0) << "\n";
      if (dbg.is_open())
        dbg << "debug: " << g.FormatDebugEpochLine("reset") << "\n";
    }
    else if (op == "I")
    {
      int64_t pts = 0;
      if (ss >> pts)
      {
        const int64_t enterNs = std::max(monoNs + 100000LL, tsMs * 1000000LL);
        const int64_t retNs = enterNs + 100000LL;
        monoNs = retNs;
        auto q = g.OnPictureInputQueued(enterNs, retNs, pts, true, false, 0);
        if (dbg.is_open())
          dbg << "debug: " << g.FormatDebugQueueLine(q) << "\n";
      }
    }
    else if (op == "O")
    {
      int bufIdx = 0;
      int64_t pts = 0;
      if (ss >> bufIdx >> pts)
      {
        auto r = g.OnPictureOutput(pts);
        if (dbg.is_open())
        {
          dbg << "debug: " << g.FormatDebugOutputLine(r.dbg) << "\n";
          if (r.closedEvent)
            dbg << "info: " << g.FormatEventLine(*r.closedEvent, 0) << "\n";
        }
      }
    }
  }
  if (auto ev = g.Finish(); ev && dbg.is_open())
    dbg << "info: " << g.FormatEventLine(*ev, 0) << "\n";
  if (dbg.is_open())
    dbg << "info: " << g.FormatDisposeLine(false) << "\n";

  const auto& st = g.GetStats();
  return ReplayCounts{st.inputs, st.outputs, st.invented, st.descending, st.events,
                      st.lostCoverage, st.ledgerEvictions};
}

void EmitSyntheticDebugLog(const std::string& outPath)
{
  std::ofstream out(outPath, std::ios::trunc);
  CHECK(out.is_open(), "open debug log output: " + outPath);

  CMediaCodecKeyframeGap g;
  CMediaCodecKeyframeGap::Options opt{30000, CMediaCodecKeyframeGap::GuardMode::WATCH};
  g.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "dbg1");

  out << "2026-01-01 00:00:00.000 T:100 info <general>: CDVDVideoCodecAndroidMediaCodec::Open "
      << g.FormatOpenLine() << "\n";
  out << "2026-01-01 00:00:00.001 T:100 debug <general>: CDVDVideoCodecAndroidMediaCodec: "
      << g.FormatDebugEpochLine("open") << "\n";

  const int64_t MS = 1000000LL;
  // Epoch 1: 1st KF, non-KF, held KF (gap 31ms, hold 21ms), plus an invented +16ms burst + normal close
  g.ShouldHoldKeyframe(true, 100 * MS);
  auto q1 = g.OnPictureInputQueued(100 * MS, 101 * MS, 1000000, true, true, 19);
  out << "debug: " << g.FormatDebugQueueLine(q1) << "\n";

  auto q2 = g.OnPictureInputQueued(106 * MS, 107 * MS, 1041708, true, false, 0);
  out << "debug: " << g.FormatDebugQueueLine(q2) << "\n";

  CHECK(g.ShouldHoldKeyframe(true, 117 * MS), "dbg log defer 1");
  CHECK(g.ShouldHoldKeyframe(true, 130 * MS), "dbg log defer 2");
  CHECK(!g.ShouldHoldKeyframe(true, 137 * MS), "dbg log release");
  auto q3 = g.OnPictureInputQueued(138 * MS, 139 * MS, 1083416, true, true, 20);
  out << "debug: " << g.FormatDebugQueueLine(q3) << "\n";

  auto q4 = g.OnPictureInputQueued(180 * MS, 181 * MS, 1700000, true, false, 0);
  out << "debug: " << g.FormatDebugQueueLine(q4) << "\n";

  for (int64_t pts : {1000000LL, 1041708LL, 1099416LL, 1115416LL, 1700000LL})
  {
    auto r = g.OnPictureOutput(pts);
    out << "debug: " << g.FormatDebugOutputLine(r.dbg) << "\n";
    if (r.closedEvent)
      out << "info: " << g.FormatEventLine(*r.closedEvent, 0) << "\n";
  }

  // Epoch 2 after Reset: seek backward cleanly
  if (auto ev = g.Reset())
    out << "info: " << g.FormatEventLine(*ev, 0) << "\n";
  out << "debug: " << g.FormatDebugEpochLine("reset") << "\n";

  auto q5 = g.OnPictureInputQueued(300 * MS, 301 * MS, 200000, true, true, 21);
  out << "debug: " << g.FormatDebugQueueLine(q5) << "\n";
  auto q6 = g.OnPictureInputQueued(310 * MS, 311 * MS, 241708, true, false, 0);
  out << "debug: " << g.FormatDebugQueueLine(q6) << "\n";
  CHECK(g.ShouldHoldKeyframe(true, 320 * MS), "dbg log ep2 defer 1");
  CHECK(!g.ShouldHoldKeyframe(true, 345 * MS), "dbg log ep2 release");
  auto q7 = g.OnPictureInputQueued(346 * MS, 347 * MS, 283416, true, true, 19);
  out << "debug: " << g.FormatDebugQueueLine(q7) << "\n";

  for (int64_t pts : {200000LL, 241708LL, 283416LL})
  {
    auto r = g.OnPictureOutput(pts);
    out << "debug: " << g.FormatDebugOutputLine(r.dbg) << "\n";
    if (r.closedEvent)
      out << "info: " << g.FormatEventLine(*r.closedEvent, 0) << "\n";
  }

  if (auto ev = g.Finish())
    out << "info: " << g.FormatEventLine(*ev, 0) << "\n";
  out << "2026-01-01 00:00:05.000 T:100 info <general>: CDVDVideoCodecAndroidMediaCodec::Dispose "
      << g.FormatDisposeLine(false) << "\n";
}

void EmitCancelledLifecycleDebugLog(const std::string& outPath)
{
  std::ofstream out(outPath, std::ios::trunc);
  CHECK(out.is_open(), "open cancel lifecycle debug log output: " + outPath);

  CMediaCodecKeyframeGap g;
  CMediaCodecKeyframeGap::Options opt{30000, CMediaCodecKeyframeGap::GuardMode::WATCH};
  g.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "lc1");

  out << "info: " << g.FormatOpenLine() << "\n";
  out << "debug: " << g.FormatDebugEpochLine("open") << "\n";

  const int64_t MS = 1000000LL;
  // Epoch 1: completed hold baseline + non-keyframe cancel + queue_fail cancel + reset cancel
  auto q1 = g.OnPictureInputQueued(100 * MS, 101 * MS, 1000000, true, true, 19);
  out << "debug: " << g.FormatDebugQueueLine(q1) << "\n";
  auto q2 = g.OnPictureInputQueued(105 * MS, 106 * MS, 1041708, true, false, 0);
  out << "debug: " << g.FormatDebugQueueLine(q2) << "\n";

  // Completed hold (2 deferrals, gap 32ms >= 30ms)
  CHECK(g.ShouldHoldKeyframe(true, 116 * MS), "lc completed defer 1");
  CHECK(g.ShouldHoldKeyframe(true, 128 * MS), "lc completed defer 2");
  CHECK(!g.ShouldHoldKeyframe(true, 137 * MS), "lc completed release");
  auto q3 = g.OnPictureInputQueued(138 * MS, 139 * MS, 1083416, true, true, 20);
  out << "debug: " << g.FormatDebugQueueLine(q3) << "\n";

  // Cancelled hold via non_keyframe arrival
  CHECK(g.ShouldHoldKeyframe(true, 145 * MS), "lc nonkf defer");
  CMediaCodecKeyframeGap::HoldCancelDebugRecord cNonKf;
  CHECK(!g.ShouldHoldKeyframe(false, 150 * MS, &cNonKf), "lc nonkf release");
  out << "debug: " << g.FormatDebugHoldCancelLine(cNonKf) << "\n";
  auto q4 = g.OnPictureInputQueued(152 * MS, 153 * MS, 1125124, true, false, 0);
  out << "debug: " << g.FormatDebugQueueLine(q4) << "\n";

  // Cancelled hold via queue_fail
  CHECK(g.ShouldHoldKeyframe(true, 160 * MS), "lc qfail defer");
  CMediaCodecKeyframeGap::HoldCancelDebugRecord cQFail;
  g.OnPictureInputFailed(162 * MS, &cQFail);
  out << "debug: " << g.FormatDebugHoldCancelLine(cQFail) << "\n";
  out << "debug: " << g.FormatDebugQueueFailLine(1166832, true) << "\n";

  for (int64_t pts : {1000000LL, 1041708LL, 1083416LL, 1125124LL})
  {
    auto r = g.OnPictureOutput(pts);
    out << "debug: " << g.FormatDebugOutputLine(r.dbg) << "\n";
  }

  // Cancelled hold via Reset
  CHECK(g.ShouldHoldKeyframe(true, 170 * MS), "lc reset defer 1");
  CHECK(g.ShouldHoldKeyframe(true, 175 * MS), "lc reset defer 2");
  CMediaCodecKeyframeGap::HoldCancelDebugRecord cReset;
  g.Reset(178 * MS, &cReset);
  out << "debug: " << g.FormatDebugHoldCancelLine(cReset) << "\n";
  out << "debug: " << g.FormatDebugEpochLine("reset") << "\n";

  // Epoch 2: clean frame + cancelled hold via Dispose
  auto q5 = g.OnPictureInputQueued(300 * MS, 301 * MS, 200000, true, true, 21);
  out << "debug: " << g.FormatDebugQueueLine(q5) << "\n";
  auto o5 = g.OnPictureOutput(200000);
  out << "debug: " << g.FormatDebugOutputLine(o5.dbg) << "\n";

  CHECK(g.ShouldHoldKeyframe(true, 310 * MS), "lc dispose defer");
  CMediaCodecKeyframeGap::HoldCancelDebugRecord cDisp;
  g.Finish(315 * MS, &cDisp);
  out << "debug: " << g.FormatDebugHoldCancelLine(cDisp) << "\n";
  out << "info: " << g.FormatDisposeLine(false) << "\n";
}

void EmitOverflowAmbiguityDebugLog(const std::string& outPath)
{
  std::ofstream out(outPath, std::ios::trunc);
  CHECK(out.is_open(), "open overflow ambiguity debug log: " + outPath);

  CMediaCodecKeyframeGap g;
  CMediaCodecKeyframeGap::Options opt{0, CMediaCodecKeyframeGap::GuardMode::WATCH};
  g.Configure(opt, "OMX.MTK.VIDEO.DECODER.HEVC", "video/hevc", true, 24000, 1001, false, 3840, 2160, "ovf1");
  out << "info: " << g.FormatOpenLine() << "\n";
  out << "debug: " << g.FormatDebugEpochLine("open") << "\n";

  const int64_t MS = 1000000LL;
  for (size_t i = 0; i < CMediaCodecKeyframeGap::MAX_WATCH_LEDGER + 10; ++i)
  {
    const int64_t enterNs = static_cast<int64_t>(i + 1) * 10 * MS;
    auto q = g.OnPictureInputQueued(enterNs, enterNs + 100000, static_cast<int64_t>(i) * 41708, true, false, 0);
    out << "debug: " << g.FormatDebugQueueLine(q) << "\n";
  }
  // Emit an evicted early frame (i=3): online marks it LOST, full-history knows it was NORMAL!
  auto o = g.OnPictureOutput(3 * 41708);
  out << "debug: " << g.FormatDebugOutputLine(o.dbg) << "\n";
  g.Finish();
  out << "info: " << g.FormatDisposeLine(false) << "\n";
}
} // namespace

int main(int argc, char** argv)
{
  if (argc < 2)
  {
    std::cerr << "Usage: " << argv[0]
              << " <fixtures-dir> [--emit-debug-log <file>] [--emit-cancel-debug-log <file>]"
                 " [--emit-fixture-debug-dir <dir>] [--emit-overflow-debug-log <file>]\n";
    return 2;
  }

  const std::string fixturesDir = argv[1];
  std::string dbgLogPath;
  std::string cancelDbgLogPath;
  std::string fixtureDbgDir;
  std::string overflowDbgLogPath;
  for (int i = 2; i < argc; ++i)
  {
    if (std::string(argv[i]) == "--emit-debug-log" && i + 1 < argc)
      dbgLogPath = argv[++i];
    else if (std::string(argv[i]) == "--emit-cancel-debug-log" && i + 1 < argc)
      cancelDbgLogPath = argv[++i];
    else if (std::string(argv[i]) == "--emit-fixture-debug-dir" && i + 1 < argc)
      fixtureDbgDir = argv[++i];
    else if (std::string(argv[i]) == "--emit-overflow-debug-log" && i + 1 < argc)
      overflowDbgLogPath = argv[++i];
  }

  char tmpl[] = "/tmp/gap1test-XXXXXX";
  char* tmp = mkdtemp(tmpl);
  assert(tmp != nullptr);
  const std::string tmpDir(tmp);

  TestOptionsParsing(tmpDir);
  TestGatingAndExactFpsBoundary();
  TestKeyframeHoldAndTiming();
  TestNalClassifier();
  TestWatcherUnitEdgeCases();
  TestLogRotationAndFailure(tmpDir);

  // Captured runs replayed through the production watcher (all 5 shifted fixtures)
  {
    const auto tr = ReplayPublicFixture(
        fixturesDir + "/timing-run.txt",
        fixtureDbgDir.empty() ? "" : (fixtureDbgDir + "/timing-run.debug.log"));
    std::cout << "timing-run.txt: inputs=" << tr.inputs << " outputs=" << tr.outputs
              << " invented=" << tr.invented << " descending=" << tr.descending
              << " events=" << tr.events << " lost_coverage=" << tr.lostCoverage
              << " ledger_evictions=" << tr.ledgerEvictions << "\n";
    CHECK(tr.invented == 6 && tr.descending == 0 && tr.events == 4 && tr.lostCoverage == 0,
          "timing-run expected invented=6 descending=0 events=4 lost=0");
  }
  {
    const auto pr = ReplayPublicFixture(
        fixturesDir + "/filmed-run.txt",
        fixtureDbgDir.empty() ? "" : (fixtureDbgDir + "/filmed-run.debug.log"));
    std::cout << "filmed-run.txt: inputs=" << pr.inputs << " outputs=" << pr.outputs
              << " invented=" << pr.invented << " descending=" << pr.descending
              << " events=" << pr.events << " lost_coverage=" << pr.lostCoverage
              << " ledger_evictions=" << pr.ledgerEvictions << "\n";
    CHECK(pr.invented == 10 && pr.descending == 0 && pr.events == 6 && pr.lostCoverage == 0,
          "filmed-run expected invented=10 descending=0 events=6 lost=0");
  }
  {
    const auto c1 = ReplayPublicFixture(
        fixturesDir + "/gap-control-1.txt",
        fixtureDbgDir.empty() ? "" : (fixtureDbgDir + "/gap-control-1.debug.log"));
    std::cout << "gap-control-1.txt: inputs=" << c1.inputs << " outputs=" << c1.outputs
              << " invented=" << c1.invented << " descending=" << c1.descending
              << " events=" << c1.events << " lost_coverage=" << c1.lostCoverage
              << " ledger_evictions=" << c1.ledgerEvictions << "\n";
    CHECK(c1.invented == 7 && c1.descending == 0 && c1.events == 5 && c1.lostCoverage == 0,
          "gap-control-1 expected invented=7 descending=0 events=5 lost=0");
  }
  {
    const auto c2 = ReplayPublicFixture(
        fixturesDir + "/gap-control-2.txt",
        fixtureDbgDir.empty() ? "" : (fixtureDbgDir + "/gap-control-2.debug.log"));
    std::cout << "gap-control-2.txt: inputs=" << c2.inputs << " outputs=" << c2.outputs
              << " invented=" << c2.invented << " descending=" << c2.descending
              << " events=" << c2.events << " lost_coverage=" << c2.lostCoverage
              << " ledger_evictions=" << c2.ledgerEvictions << "\n";
    CHECK(c2.invented == 3 && c2.descending == 0 && c2.events == 2 && c2.lostCoverage == 0,
          "gap-control-2 expected invented=3 descending=0 events=2 lost=0");
  }
  {
    const auto t1 = ReplayPublicFixture(
        fixturesDir + "/gap-treatment-1.txt",
        fixtureDbgDir.empty() ? "" : (fixtureDbgDir + "/gap-treatment-1.debug.log"));
    std::cout << "gap-treatment-1.txt: inputs=" << t1.inputs << " outputs=" << t1.outputs
              << " invented=" << t1.invented << " descending=" << t1.descending
              << " events=" << t1.events << " lost_coverage=" << t1.lostCoverage
              << " ledger_evictions=" << t1.ledgerEvictions << "\n";
    CHECK(t1.invented == 0 && t1.descending == 0 && t1.events == 0 && t1.lostCoverage == 0,
          "gap-treatment-1 expected invented=0 descending=0 events=0 lost=0");
  }

  if (!dbgLogPath.empty())
    EmitSyntheticDebugLog(dbgLogPath);
  if (!cancelDbgLogPath.empty())
    EmitCancelledLifecycleDebugLog(cancelDbgLogPath);
  if (!overflowDbgLogPath.empty())
    EmitOverflowAmbiguityDebugLog(overflowDbgLogPath);

  std::cout << "test_keyframe_gap: " << g_checks << " checks, " << g_failed << " failed\n";
  return g_failed == 0 ? 0 : 1;
}
