#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Independent offline recount & slot verifier for keyframe-gap patch debug logs.

Runs TWO independent per-epoch ledgers over every validated raw q/out record:
  1. Online bounded 512-entry ledger mirror: verifies exact 1:1 agreement with
     every logged mtk_gap_dbg out classification and every mtk_gap dispose counter.
  2. Unbounded full-history-per-epoch offline ledger: retains every validated
     queued input PTS for the whole epoch (no 512-entry eviction) to certify
     whether unmatched online ledger evictions (e.g., from substituted positive-
     control labels) caused any actual classification ambiguity or coverage loss.

Reports both online_coverage_clean (online_coverage_issues) and full_history
certification explicitly. Positive controls with online evictions pass only when
the unbounded full-history cross-check certifies 100% of raw output
classifications and event counts with zero lost_coverage, zero disagreements,
zero invalid PTS, and intact persistence (log_failed=0).
"""
import argparse, bisect, json, re, sys
from collections import deque

NORMAL_TOL_US = 2
INVENTED_TOL_US = 1000
EVENT_GROUP_US = 500000
MAX_LEDGER = 512

VALID_MODES = {"A", "B", "C", "custom"}
VALID_GUARDS = {"watch", "correct"}
VALID_CLASSES = {"normal", "near", "invented", "lost"}
VALID_CANCEL_REASONS = {"reset", "queue_fail", "dispose", "non_keyframe", "clock_rollback", "gate_disabled"}
VALID_GATE_REASONS = {
    "active", "gap_disabled_config", "high_fps", "unknown_fps",
    "no_surface", "non_hevc", "non_mtk_decoder",
}

def parse_kv(tokens):
    out = {}
    bad = []
    for t in tokens:
        if "=" not in t:
            bad.append(t)
            continue
        k, v = t.split("=", 1)
        if not k or v == "":
            bad.append(t)
            continue
        if k in out:
            bad.append(f"dup:{k}")
            continue
        out[k] = v
    return out, bad

def parse_int(kv, key, errs, lineno, lo=None, hi=None):
    if key not in kv:
        errs.append(f"line {lineno}: missing {key}")
        return None
    try:
        val = int(kv[key])
    except ValueError:
        errs.append(f"line {lineno}: non-integer {key}={kv[key]!r}")
        return None
    if lo is not None and val < lo:
        errs.append(f"line {lineno}: {key}={val} < {lo}")
    if hi is not None and val > hi:
        errs.append(f"line {lineno}: {key}={val} > {hi}")
    return val

def parse_bool01(kv, key, errs, lineno):
    if key not in kv:
        errs.append(f"line {lineno}: missing {key}")
        return None
    if kv[key] not in ("0", "1"):
        errs.append(f"line {lineno}: invalid bool {key}={kv[key]!r}")
        return None
    return int(kv[key])

def parse_enum(kv, key, allowed, errs, lineno):
    if key not in kv:
        errs.append(f"line {lineno}: missing {key}")
        return None
    if kv[key] not in allowed:
        errs.append(f"line {lineno}: invalid {key}={kv[key]!r}")
        return None
    return kv[key]

def fh_add_input(s, pts):
    counts = s["fh_counts"]
    if pts in counts:
        counts[pts][0] += 1
        counts[pts][1] += 1
    else:
        counts[pts] = [1, 1]  # [total, unmatched]
        bisect.insort(s["fh_keys"], pts)

def fh_classify_output(s, raw_pts):
    keys = s["fh_keys"]
    counts = s["fh_counts"]
    best_diff = None
    best_key = None
    best_unmatched = False
    if keys:
        pos = bisect.bisect_left(keys, raw_pts)
        for cand_idx in (pos - 1, pos):
            if 0 <= cand_idx < len(keys):
                k = keys[cand_idx]
                d = abs(k - raw_pts)
                unm = counts[k][1] > 0
                if best_diff is None or d < best_diff or (d == best_diff and unm and not best_unmatched):
                    best_diff = d
                    best_key = k
                    best_unmatched = unm

    if best_key is not None and best_diff <= NORMAL_TOL_US:
        if counts[best_key][1] > 0:
            counts[best_key][1] -= 1
        return "normal", best_key, best_diff
    if best_key is not None and best_diff <= INVENTED_TOL_US:
        if counts[best_key][1] > 0:
            counts[best_key][1] -= 1
        s["fh_near"] += 1
        return "near", best_key, best_diff
    if s["fh_unmatched_invalid"] > 0:
        s["fh_unmatched_invalid"] -= 1
        s["fh_lost_coverage"] += 1
        return "lost", None, best_diff
    s["fh_invented"] += 1
    return "invented", None, best_diff

def recount_log(path, expect=None):
    expect = expect or {}
    sessions = {}
    session_order = []
    global_errors = []

    def get_sess(sid):
        if sid not in sessions:
            session_order.append(sid)
            sessions[sid] = {
                "sid": sid,
                "open": None,
                "open_count": 0,
                "dispose": None,
                "dispose_count": 0,
                "cur_meta": None,
                "epoch": 0,
                "epochs": 0,
                "resets": 0,
                "seen_open_ep": False,
                "inputs": 0,
                "outputs": 0,
                "keyframes": 0,
                "held": 0,
                "deferrals": 0,
                "cancelled_holds": 0,
                "input_fail": 0,
                "invalid_in_pts": 0,
                "invalid_out_pts": 0,
                "min_gap_enter_ns": None,
                "min_gap_return_ns": None,
                "max_hold_ns": 0,
                # Bounded 512-entry online mirror
                "invented": 0,
                "descending": 0,
                "near": 0,
                "lost_coverage": 0,
                "ledger_evictions": 0,
                "events": 0,
                "prev_ret_ns": None,
                "ledger": deque(),
                "evicted_min": None,
                "evicted_max": None,
                "evicted_pts_set": set(),
                "unmatched_invalid": 0,
                "prev_out": None,
                "open_ev_last": None,
                # Unbounded full-history-per-epoch offline ledger
                "fh_keys": [],
                "fh_counts": {},
                "fh_unmatched_invalid": 0,
                "fh_invented": 0,
                "fh_descending": 0,
                "fh_near": 0,
                "fh_lost_coverage": 0,
                "fh_events": 0,
                "fh_prev_out": None,
                "fh_open_ev_last": None,
                "fh_disagreements": [],
                "fh_evicted_later_output": 0,
                # Diagnostics
                "errors": [],
                "online_coverage_issues": [],
                "coverage_issues": [],
                "expectation_errors": [],
            }
        return sessions[sid]

    def clear_epoch(s):
        s["prev_ret_ns"] = None
        s["ledger"].clear()
        s["evicted_min"] = None
        s["evicted_max"] = None
        s["evicted_pts_set"].clear()
        s["unmatched_invalid"] = 0
        s["prev_out"] = None
        s["open_ev_last"] = None
        s["fh_keys"].clear()
        s["fh_counts"].clear()
        s["fh_unmatched_invalid"] = 0
        s["fh_prev_out"] = None
        s["fh_open_ev_last"] = None

    with open(path, "r", errors="replace") as f:
        for lineno, line in enumerate(f, 1):
            if "mtk_gap" not in line:
                continue
            m = re.search(r"\b(mtk_gap_dbg|mtk_gap)\s+(\S+)(?:\s+(.*))?$", line)
            if not m:
                global_errors.append(f"line {lineno}: malformed mtk_gap record")
                continue
            prefix, kind, rest = m.group(1), m.group(2), (m.group(3) or "").strip()
            if prefix == "mtk_gap" and kind == "summary_write_failed":
                global_errors.append(f"line {lineno}: summary_write_failed recorded in log")
                continue

            kv, bad_tokens = parse_kv(rest.split()) if rest else ({}, [])
            if bad_tokens:
                global_errors.append(f"line {lineno}: malformed tokens {bad_tokens}")
                continue
            sid = kv.get("sid")
            if not sid:
                global_errors.append(f"line {lineno}: missing sid on {prefix} {kind}")
                continue

            s = get_sess(sid)
            errs = s["errors"]

            if s["dispose_count"] > 0:
                errs.append(f"line {lineno}: record {prefix} {kind} after dispose")
                continue

            if prefix == "mtk_gap":
                if kind == "open":
                    s["open_count"] += 1
                    if s["open_count"] > 1:
                        errs.append(f"line {lineno}: duplicate mtk_gap open")
                        continue
                    if s["epochs"] > 0 or s["inputs"] > 0 or s["outputs"] > 0:
                        errs.append(f"line {lineno}: mtk_gap open appeared after activity")
                    for req in ("decoder", "mime", "res", "fps"):
                        if req not in kv:
                            errs.append(f"line {lineno}: open missing {req}")
                    parse_bool01(kv, "surface", errs, lineno)
                    parse_bool01(kv, "dv", errs, lineno)
                    parse_enum(kv, "mode", VALID_MODES, errs, lineno)
                    parse_enum(kv, "guard", VALID_GUARDS, errs, lineno)
                    parse_int(kv, "cfg_gap_us", errs, lineno, lo=0)
                    parse_int(kv, "eff_gap_us", errs, lineno, lo=0)
                    parse_bool01(kv, "gap_active", errs, lineno)
                    parse_bool01(kv, "watch_active", errs, lineno)
                    parse_enum(kv, "gate_reason", VALID_GATE_REASONS, errs, lineno)
                    s["open"] = kv
                    s["cur_meta"] = {
                        "decoder": kv.get("decoder"),
                        "mime": kv.get("mime"),
                        "surface": kv.get("surface"),
                        "mode": kv.get("mode"),
                        "guard": kv.get("guard"),
                        "eff_gap_us": kv.get("eff_gap_us"),
                        "gap_active": kv.get("gap_active"),
                        "watch_active": kv.get("watch_active"),
                        "gate_reason": kv.get("gate_reason"),
                    }
                elif kind == "reconfigure":
                    if s["open_count"] != 1:
                        errs.append(f"line {lineno}: reconfigure before open")
                        continue
                    ep = parse_int(kv, "ep", errs, lineno, lo=1)
                    if ep is not None and ep != s["epoch"]:
                        errs.append(f"line {lineno}: reconfigure ep={ep} != {s['epoch']}")
                    parse_enum(kv, "mode", VALID_MODES, errs, lineno)
                    parse_int(kv, "eff_gap_us", errs, lineno, lo=0)
                    parse_bool01(kv, "gap_active", errs, lineno)
                    parse_bool01(kv, "watch_active", errs, lineno)
                    parse_enum(kv, "gate_reason", VALID_GATE_REASONS, errs, lineno)
                    if s["cur_meta"] is not None:
                        for mk in ("mode", "eff_gap_us", "gap_active", "watch_active", "gate_reason"):
                            if mk in kv:
                                s["cur_meta"][mk] = kv[mk]
                elif kind == "event":
                    if s["open_count"] != 1:
                        errs.append(f"line {lineno}: event before open")
                elif kind == "dispose":
                    s["dispose_count"] += 1
                    if s["open_count"] != 1:
                        errs.append(f"line {lineno}: dispose without prior open")
                    s["dispose"] = kv
                else:
                    errs.append(f"line {lineno}: unknown mtk_gap kind={kind!r}")
                continue

            # prefix == "mtk_gap_dbg"
            if s["open_count"] != 1:
                errs.append(f"line {lineno}: {prefix} {kind} before mtk_gap open")
                continue

            if kind == "ep":
                ep = parse_int(kv, "ep", errs, lineno, lo=1)
                reason = kv.get("reason")
                if reason not in ("open", "reset"):
                    errs.append(f"line {lineno}: invalid ep reason={reason!r}")
                    continue
                if ep is None:
                    continue
                if reason == "open":
                    if s["seen_open_ep"] or s["epochs"] != 0 or ep != 1:
                        errs.append(f"line {lineno}: invalid open ep={ep} (epochs={s['epochs']})")
                        continue
                    s["seen_open_ep"] = True
                    s["epoch"] = 1
                    s["epochs"] = 1
                    clear_epoch(s)
                else:
                    if not s["seen_open_ep"] or ep != s["epoch"] + 1:
                        errs.append(f"line {lineno}: non-contiguous reset ep={ep} after {s['epoch']}")
                        continue
                    s["epoch"] = ep
                    s["epochs"] += 1
                    s["resets"] += 1
                    clear_epoch(s)
                continue

            if not s["seen_open_ep"]:
                errs.append(f"line {lineno}: {prefix} {kind} before ep=1 reason=open")
                continue

            if kind == "kf_cancel":
                ep = parse_int(kv, "ep", errs, lineno, lo=1)
                reason = parse_enum(kv, "reason", VALID_CANCEL_REASONS, errs, lineno)
                first_defer_ns = parse_int(kv, "first_defer_ns", errs, lineno, lo=1)
                cancel_ns = parse_int(kv, "cancel_ns", errs, lineno, lo=1)
                elapsed_ns = parse_int(kv, "elapsed_ns", errs, lineno, lo=0)
                defers = parse_int(kv, "deferrals", errs, lineno, lo=1)
                if ep is not None and ep != s["epoch"]:
                    errs.append(f"line {lineno}: kf_cancel ep={ep} != {s['epoch']}")
                if first_defer_ns is not None and cancel_ns is not None and elapsed_ns is not None:
                    if cancel_ns < first_defer_ns:
                        errs.append(f"line {lineno}: kf_cancel cancel_ns={cancel_ns} < first_defer_ns={first_defer_ns}")
                    elif cancel_ns - first_defer_ns != elapsed_ns:
                        errs.append(f"line {lineno}: kf_cancel elapsed_ns={elapsed_ns} != {cancel_ns - first_defer_ns}")
                if (first_defer_ns is not None and s["prev_ret_ns"] is not None
                        and reason != "clock_rollback" and first_defer_ns < s["prev_ret_ns"]):
                    errs.append(f"line {lineno}: kf_cancel first_defer_ns={first_defer_ns} < prev_ret_ns={s['prev_ret_ns']}")
                if defers is not None:
                    s["held"] += 1
                    s["deferrals"] += defers
                    s["cancelled_holds"] += 1
            elif kind == "qfail":
                ep = parse_int(kv, "ep", errs, lineno, lo=1)
                parse_int(kv, "pts", errs, lineno)
                parse_bool01(kv, "kf", errs, lineno)
                if ep is not None and ep != s["epoch"]:
                    errs.append(f"line {lineno}: qfail ep={ep} != {s['epoch']}")
                s["input_fail"] += 1
            elif kind == "out_invalid":
                ep = parse_int(kv, "ep", errs, lineno, lo=1)
                if ep is not None and ep != s["epoch"]:
                    errs.append(f"line {lineno}: out_invalid ep={ep} != {s['epoch']}")
                s["invalid_out_pts"] += 1
            elif kind == "q":
                ep = parse_int(kv, "ep", errs, lineno, lo=1)
                seq = parse_int(kv, "seq", errs, lineno, lo=1)
                pts = parse_int(kv, "pts", errs, lineno)
                has_pts = parse_bool01(kv, "has_pts", errs, lineno)
                is_kf = parse_bool01(kv, "kf", errs, lineno)
                parse_int(kv, "nal", errs, lineno, lo=0, hi=63)
                enter_ns = parse_int(kv, "enter_ns", errs, lineno, lo=1)
                ret_ns = parse_int(kv, "ret_ns", errs, lineno, lo=1)
                rec_prev = parse_int(kv, "prev_ret_ns", errs, lineno, lo=-1)
                rec_gap_enter = parse_int(kv, "gap_enter_ns", errs, lineno)
                first_defer_ns = parse_int(kv, "first_defer_ns", errs, lineno, lo=0)
                rec_hold = parse_int(kv, "hold_ns", errs, lineno, lo=0)
                defers = parse_int(kv, "deferrals", errs, lineno, lo=0)

                if None in (ep, seq, pts, has_pts, is_kf, enter_ns, ret_ns, rec_prev,
                            rec_gap_enter, first_defer_ns, rec_hold, defers):
                    continue
                if ep != s["epoch"]:
                    errs.append(f"line {lineno}: q ep={ep} != {s['epoch']}")
                if seq != s["inputs"] + 1:
                    errs.append(f"line {lineno}: q seq={seq} != expected {s['inputs'] + 1}")
                if ret_ns < enter_ns:
                    errs.append(f"line {lineno}: q ret_ns={ret_ns} < enter_ns={enter_ns}")
                if s["prev_ret_ns"] is not None and enter_ns < s["prev_ret_ns"]:
                    errs.append(f"line {lineno}: q enter_ns={enter_ns} < prev_ret_ns={s['prev_ret_ns']}")

                exp_prev = -1 if s["prev_ret_ns"] is None else s["prev_ret_ns"]
                if rec_prev != exp_prev:
                    errs.append(f"line {lineno}: prev_ret_ns {rec_prev} != {exp_prev}")
                exp_gap_enter = -1 if s["prev_ret_ns"] is None else (enter_ns - s["prev_ret_ns"])
                if rec_gap_enter != exp_gap_enter:
                    errs.append(f"line {lineno}: gap_enter_ns {rec_gap_enter} != {exp_gap_enter}")

                if defers == 0:
                    if first_defer_ns != 0 or rec_hold != 0:
                        errs.append(f"line {lineno}: deferrals=0 but first_defer_ns={first_defer_ns} hold_ns={rec_hold}")
                    exp_hold = 0
                else:
                    if is_kf != 1:
                        errs.append(f"line {lineno}: non-keyframe has deferrals={defers}")
                    if s["prev_ret_ns"] is None:
                        errs.append(f"line {lineno}: first input in epoch has deferrals={defers}")
                    if first_defer_ns <= 0:
                        errs.append(f"line {lineno}: deferrals={defers} with first_defer_ns={first_defer_ns}")
                    elif first_defer_ns > enter_ns:
                        errs.append(f"line {lineno}: first_defer_ns={first_defer_ns} > enter_ns={enter_ns}")
                    elif s["prev_ret_ns"] is not None and first_defer_ns < s["prev_ret_ns"]:
                        errs.append(f"line {lineno}: first_defer_ns={first_defer_ns} < prev_ret_ns={s['prev_ret_ns']}")
                    exp_hold = max(0, enter_ns - first_defer_ns) if first_defer_ns > 0 else 0
                    if rec_hold != exp_hold:
                        errs.append(f"line {lineno}: hold_ns {rec_hold} != {exp_hold}")

                s["inputs"] += 1
                if is_kf == 1:
                    s["keyframes"] += 1
                    if s["prev_ret_ns"] is not None:
                        gap_ret = ret_ns - s["prev_ret_ns"]
                        if s["min_gap_enter_ns"] is None or exp_gap_enter < s["min_gap_enter_ns"]:
                            s["min_gap_enter_ns"] = exp_gap_enter
                        if s["min_gap_return_ns"] is None or gap_ret < s["min_gap_return_ns"]:
                            s["min_gap_return_ns"] = gap_ret
                    if defers > 0:
                        s["held"] += 1
                        s["deferrals"] += defers
                    if exp_hold > s["max_hold_ns"]:
                        s["max_hold_ns"] = exp_hold
                s["prev_ret_ns"] = ret_ns

                if has_pts == 1:
                    if len(s["ledger"]) >= MAX_LEDGER:
                        ev_pts, ev_matched = s["ledger"].popleft()
                        if not ev_matched:
                            s["ledger_evictions"] += 1
                            s["evicted_pts_set"].add(ev_pts)
                            s["evicted_min"] = ev_pts if s["evicted_min"] is None else min(s["evicted_min"], ev_pts)
                            s["evicted_max"] = ev_pts if s["evicted_max"] is None else max(s["evicted_max"], ev_pts)
                    s["ledger"].append([pts, False])
                    fh_add_input(s, pts)
                else:
                    s["invalid_in_pts"] += 1
                    s["unmatched_invalid"] += 1
                    s["fh_unmatched_invalid"] += 1
            elif kind == "out":
                ep = parse_int(kv, "ep", errs, lineno, lo=1)
                seq = parse_int(kv, "seq", errs, lineno, lo=1)
                raw_pts = parse_int(kv, "raw_pts", errs, lineno)
                cls_logged = parse_enum(kv, "cls", VALID_CLASSES, errs, lineno)
                desc_logged = parse_bool01(kv, "desc", errs, lineno)
                parse_int(kv, "diff_us", errs, lineno, lo=-1)
                if "match_pts" not in kv:
                    errs.append(f"line {lineno}: out missing match_pts")
                elif kv["match_pts"] != "none":
                    parse_int(kv, "match_pts", errs, lineno)

                if None in (ep, seq, raw_pts, cls_logged, desc_logged):
                    continue
                if ep != s["epoch"]:
                    errs.append(f"line {lineno}: out ep={ep} != {s['epoch']}")
                if seq != s["outputs"] + 1:
                    errs.append(f"line {lineno}: out seq={seq} != expected {s['outputs'] + 1}")
                s["outputs"] += 1

                # 1. Online bounded 512-entry ledger mirror
                best_diff = None
                best_idx = None
                best_unmatched = False
                for idx, (lpts, matched) in enumerate(s["ledger"]):
                    d = abs(lpts - raw_pts)
                    unm = not matched
                    if best_diff is None or d < best_diff or (d == best_diff and unm and not best_unmatched):
                        best_diff = d
                        best_idx = idx
                        best_unmatched = unm

                if best_idx is not None and best_diff <= NORMAL_TOL_US:
                    cls = "normal"
                    s["ledger"][best_idx][1] = True
                elif best_idx is not None and best_diff <= INVENTED_TOL_US:
                    cls = "near"
                    s["ledger"][best_idx][1] = True
                    s["near"] += 1
                else:
                    if (s["evicted_min"] is not None and
                        raw_pts >= s["evicted_min"] - INVENTED_TOL_US and
                        raw_pts <= s["evicted_max"] + INVENTED_TOL_US):
                        cls = "lost"
                        s["lost_coverage"] += 1
                    elif s["unmatched_invalid"] > 0:
                        cls = "lost"
                        s["lost_coverage"] += 1
                        s["unmatched_invalid"] -= 1
                    else:
                        cls = "invented"
                        s["invented"] += 1

                desc = (s["prev_out"] is not None and raw_pts < s["prev_out"])
                if desc:
                    s["descending"] += 1
                if cls_logged != cls or (desc_logged == 1) != desc:
                    errs.append(f"line {lineno}: out cls/desc mismatch log=({cls_logged},{desc_logged}) recount=({cls},{int(desc)})")

                if cls == "invented" or desc:
                    if s["open_ev_last"] is not None and abs(raw_pts - s["open_ev_last"]) < EVENT_GROUP_US:
                        s["open_ev_last"] = raw_pts
                    else:
                        s["events"] += 1
                        s["open_ev_last"] = raw_pts
                elif s["open_ev_last"] is not None and abs(raw_pts - s["open_ev_last"]) >= EVENT_GROUP_US:
                    s["open_ev_last"] = None
                s["prev_out"] = raw_pts

                # 2. Independent unbounded full-history-per-epoch ledger
                fh_cls, fh_match_key, _ = fh_classify_output(s, raw_pts)
                fh_desc = (s["fh_prev_out"] is not None and raw_pts < s["fh_prev_out"])
                if fh_desc:
                    s["fh_descending"] += 1
                if fh_cls == "invented" or fh_desc:
                    if s["fh_open_ev_last"] is not None and abs(raw_pts - s["fh_open_ev_last"]) < EVENT_GROUP_US:
                        s["fh_open_ev_last"] = raw_pts
                    else:
                        s["fh_events"] += 1
                        s["fh_open_ev_last"] = raw_pts
                elif s["fh_open_ev_last"] is not None and abs(raw_pts - s["fh_open_ev_last"]) >= EVENT_GROUP_US:
                    s["fh_open_ev_last"] = None
                s["fh_prev_out"] = raw_pts

                if fh_match_key is not None and fh_match_key in s["evicted_pts_set"]:
                    s["fh_evicted_later_output"] += 1
                if fh_cls != cls or fh_desc != desc:
                    if len(s["fh_disagreements"]) < 16:
                        s["fh_disagreements"].append(
                            f"line {lineno}: seq={seq} raw_pts={raw_pts} online=({cls},{int(desc)}) full_history=({fh_cls},{int(fh_desc)})"
                        )
            else:
                errs.append(f"line {lineno}: unknown mtk_gap_dbg kind={kind!r}")

    if not session_order:
        global_errors.append("no sessions found in log")

    report = []
    for sid in session_order:
        s = sessions[sid]
        errs = s["errors"]
        online_cov = s["online_coverage_issues"]
        cov = s["coverage_issues"]
        exp_errs = s["expectation_errors"]

        if s["open_count"] != 1:
            errs.append(f"open_count={s['open_count']} (expected 1)")
        if not s["seen_open_ep"]:
            errs.append("missing mtk_gap_dbg ep=1 reason=open")
        if s["dispose_count"] != 1:
            errs.append(f"dispose_count={s['dispose_count']} (expected 1)")

        disp = s["dispose"]
        if disp is not None:
            if s["cur_meta"] is not None:
                for mk, mv in s["cur_meta"].items():
                    if disp.get(mk) != mv:
                        errs.append(f"metadata mismatch {mk}: open/reconf={mv} dispose={disp.get(mk)}")

            checks = [
                ("epochs", str(s["epochs"])),
                ("resets", str(s["resets"])),
                ("inputs", str(s["inputs"])),
                ("outputs", str(s["outputs"])),
                ("keyframes", str(s["keyframes"])),
                ("held", str(s["held"])),
                ("deferrals", str(s["deferrals"])),
                ("cancelled_holds", str(s["cancelled_holds"])),
                ("events", str(s["events"])),
                ("invented", str(s["invented"])),
                ("descending", str(s["descending"])),
                ("near", str(s["near"])),
                ("lost_coverage", str(s["lost_coverage"])),
                ("ledger_evictions", str(s["ledger_evictions"])),
                ("invalid_in_pts", str(s["invalid_in_pts"])),
                ("invalid_out_pts", str(s["invalid_out_pts"])),
                ("input_fail", str(s["input_fail"])),
                ("min_gap_enter_ms", "n/a" if s["min_gap_enter_ns"] is None else f"{s['min_gap_enter_ns']/1e6:.2f}"),
                ("min_gap_return_ms", "n/a" if s["min_gap_return_ns"] is None else f"{s['min_gap_return_ns']/1e6:.2f}"),
                ("max_hold_ms", f"{s['max_hold_ns']/1e6:.2f}"),
            ]
            for k, exp_v in checks:
                got = disp.get(k)
                if got != exp_v:
                    errs.append(f"dispose mismatch {k}: dispose={got} recount={exp_v}")

            lf = disp.get("log_failed")
            if lf not in ("0", "1"):
                errs.append(f"invalid dispose log_failed={lf!r}")
            elif lf == "1":
                online_cov.append("log_failed=1")
                cov.append("log_failed=1")

            if disp.get("watch_active") != "1":
                msg = f"watch_active={disp.get('watch_active')}"
                online_cov.append(msg)
                cov.append(msg)

        # Online-bounded coverage issues (always reported explicitly!)
        if s["lost_coverage"] > 0:
            online_cov.append(f"lost_coverage={s['lost_coverage']}")
            cov.append(f"lost_coverage={s['lost_coverage']}")
        if s["ledger_evictions"] > 0:
            online_cov.append(f"ledger_evictions={s['ledger_evictions']}")
        if s["invalid_in_pts"] > 0:
            msg = f"invalid_in_pts={s['invalid_in_pts']}"
            online_cov.append(msg)
            cov.append(msg)
        if s["invalid_out_pts"] > 0:
            msg = f"invalid_out_pts={s['invalid_out_pts']}"
            online_cov.append(msg)
            cov.append(msg)
        if s["outputs"] == 0:
            online_cov.append("outputs=0")
            cov.append("outputs=0")

        # Full-history offline cross-check
        fh_count_mismatch = (
            s["fh_events"] != s["events"]
            or s["fh_invented"] != s["invented"]
            or s["fh_descending"] != s["descending"]
            or s["fh_near"] != s["near"]
            or s["fh_lost_coverage"] != 0
        )
        if s["fh_disagreements"]:
            cov.append(f"full_history_disagreements={len(s['fh_disagreements'])}")
        if s["fh_evicted_later_output"] > 0:
            cov.append(f"evicted_pts_output_later={s['fh_evicted_later_output']}")
        if fh_count_mismatch:
            cov.append(
                f"full_history_count_mismatch(fh={s['fh_events']}/{s['fh_invented']}/{s['fh_descending']}/{s['fh_near']} "
                f"online={s['events']}/{s['invented']}/{s['descending']}/{s['near']})"
            )

        meta = s["cur_meta"] or {}
        if expect.get("mode") and meta.get("mode") != expect["mode"]:
            exp_errs.append(f"expected mode={expect['mode']} got {meta.get('mode')}")
        if expect.get("decoder") and meta.get("decoder") != expect["decoder"]:
            exp_errs.append(f"expected decoder={expect['decoder']} got {meta.get('decoder')}")
        if expect.get("mime") and meta.get("mime") != expect["mime"]:
            exp_errs.append(f"expected mime={expect['mime']} got {meta.get('mime')}")
        if expect.get("surface") is not None and meta.get("surface") != str(expect["surface"]):
            exp_errs.append(f"expected surface={expect['surface']} got {meta.get('surface')}")
        if expect.get("gate_reason") and meta.get("gate_reason") != expect["gate_reason"]:
            exp_errs.append(f"expected gate_reason={expect['gate_reason']} got {meta.get('gate_reason')}")
        if expect.get("min_outputs") is not None and s["outputs"] < expect["min_outputs"]:
            exp_errs.append(f"outputs={s['outputs']} < min_outputs={expect['min_outputs']}")
        if expect.get("min_gap_ms") is not None:
            if s["min_gap_enter_ns"] is None:
                exp_errs.append(f"no inter-frame keyframe gap observed (expected >= {expect['min_gap_ms']} ms)")
            elif s["min_gap_enter_ns"] < int(expect["min_gap_ms"] * 1e6):
                exp_errs.append(f"min_gap_enter_ms={s['min_gap_enter_ns']/1e6:.3f} < {expect['min_gap_ms']}")

        recount_ok = len(errs) == 0
        online_coverage_clean = recount_ok and len(online_cov) == 0
        full_history_certified = recount_ok and len(cov) == 0
        coverage_ok = full_history_certified

        eff_gap_us = int(meta["eff_gap_us"]) if meta.get("eff_gap_us", "").isdigit() else 0
        gap_active = meta.get("gap_active") == "1"
        gap_met = (not gap_active) or (s["min_gap_enter_ns"] is None) or (s["min_gap_enter_ns"] >= eff_gap_us * 1000)
        # Clean exposure strictly requires BOTH online_coverage_clean (0 online evictions) AND full_history_certified AND 0 anomalies!
        clean_exposure = (
            online_coverage_clean
            and full_history_certified
            and gap_met
            and s["events"] == 0
            and s["invented"] == 0
            and s["descending"] == 0
        )
        if expect.get("require_clean") and not clean_exposure:
            exp_errs.append(
                f"require_clean failed (online_coverage_clean={online_coverage_clean} "
                f"events={s['events']} invented={s['invented']} descending={s['descending']} gap_met={gap_met})"
            )
        expectation_ok = len(exp_errs) == 0

        report.append({
            "sid": sid,
            "recount_ok": recount_ok,
            "online_coverage_clean": online_coverage_clean,
            "full_history_certified": full_history_certified,
            "coverage_ok": coverage_ok,
            "clean_exposure": clean_exposure,
            "expectation_ok": expectation_ok,
            "ok": recount_ok and coverage_ok and expectation_ok,
            "epochs": s["epochs"],
            "resets": s["resets"],
            "inputs": s["inputs"],
            "outputs": s["outputs"],
            "keyframes": s["keyframes"],
            "held": s["held"],
            "deferrals": s["deferrals"],
            "cancelled_holds": s["cancelled_holds"],
            "min_gap_enter_ms": None if s["min_gap_enter_ns"] is None else round(s["min_gap_enter_ns"] / 1e6, 3),
            "min_gap_return_ms": None if s["min_gap_return_ns"] is None else round(s["min_gap_return_ns"] / 1e6, 3),
            "max_hold_ms": round(s["max_hold_ns"] / 1e6, 3),
            "events": s["events"],
            "invented": s["invented"],
            "descending": s["descending"],
            "near": s["near"],
            "lost_coverage": s["lost_coverage"],
            "ledger_evictions": s["ledger_evictions"],
            "full_history": {
                "certified": full_history_certified,
                "events": s["fh_events"],
                "invented": s["fh_invented"],
                "descending": s["fh_descending"],
                "near": s["fh_near"],
                "lost_coverage": s["fh_lost_coverage"],
                "evicted_later_output": s["fh_evicted_later_output"],
                "disagreements": s["fh_disagreements"],
            },
            "errors": errs,
            "online_coverage_issues": online_cov,
            "coverage_issues": cov,
            "expectation_errors": exp_errs,
        })

    if expect.get("session_count") is not None and len(report) != expect["session_count"]:
        global_errors.append(f"session_count={len(report)} != expected {expect['session_count']}")

    overall_ok = (len(global_errors) == 0) and (len(report) > 0) and all(r["ok"] for r in report)
    return overall_ok, {"ok": overall_ok, "global_errors": global_errors, "sessions": report}

def main():
    ap = argparse.ArgumentParser(description="Independent offline recount & slot verifier for keyframe-gap patch debug logs")
    ap.add_argument("log_path")
    ap.add_argument("--expect-mode", dest="mode")
    ap.add_argument("--expect-decoder", dest="decoder")
    ap.add_argument("--expect-mime", dest="mime")
    ap.add_argument("--expect-surface", dest="surface", type=int)
    ap.add_argument("--expect-gate-reason", dest="gate_reason")
    ap.add_argument("--min-outputs", dest="min_outputs", type=int)
    ap.add_argument("--expect-min-gap-ms", dest="min_gap_ms", type=float)
    ap.add_argument("--expect-sessions", dest="session_count", type=int)
    ap.add_argument("--require-clean", dest="require_clean", action="store_true")
    args = ap.parse_args()
    expect = {k: v for k, v in vars(args).items() if k != "log_path" and v is not None}
    ok, payload = recount_log(args.log_path, expect=expect)
    print(json.dumps(payload, indent=2))
    sys.exit(0 if ok else 1)

if __name__ == "__main__":
    main()
