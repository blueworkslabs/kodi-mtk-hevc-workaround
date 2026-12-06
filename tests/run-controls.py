#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Negative controls for the tests.

Each control breaks the workaround or keyframe-gap logic (or tampers with a debug log) on purpose,
in a temporary copy, and the tests or recount validator must then fail.
A control that passes means the tests no longer guard that behaviour.

usage: tests/run-controls.py <patched-kodi-directory>
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FIXTURES = os.path.join(HERE, 'fixtures')
RECOUNT = os.path.join(HERE, 'recount_gap1_debug.py')
CXX = os.environ.get('CXX', 'g++')

# (name, file, text to replace, replacement)
REORDER_MUTATIONS = [
    ('late pictures restored in descending order', 'cpp',
     'const int64_t restored = m_missing.front();\n        m_missing.pop_front();',
     'const int64_t restored = m_missing.back();\n        m_missing.pop_back();'),
    ('never hold', 'cpp',
     'if (!missing.empty() && missing.size() <= MAX_MISSING && pts - m_lastOut <= MAX_GAP_US)',
     'if (false)'),
    ('no gap limit', 'cpp',
     'missing.size() <= MAX_MISSING && pts - m_lastOut <= MAX_GAP_US)',
     'missing.size() <= MAX_MISSING)'),
    ('no lower step limit', 'cpp',
     'step < MIN_STEP_US || step > MAX_STEP_US', 'step <= 0 || step > MAX_STEP_US'),
    ('no upper step limit', 'cpp',
     'step < MIN_STEP_US || step > MAX_STEP_US', 'step < MIN_STEP_US'),
    ('late label may pass the next queued picture', 'cpp',
     'return queued > m_heldPts && queued <= pts;', 'return false && queued == pts;'),
    ('picture without pts skips Abandon', 'cpp',
     '  Result result = Abandon();\n  result.Add(Source::CURRENT, 0);',
     '  Result result;\n  result.Add(Source::CURRENT, 0);'),
    ('Abandon keeps the held picture', 'cpp',
     '  if (m_holding)\n    ReleaseHeld(result, Event::GAVE_UP);\n  Disable();', '  Disable();'),
    ('Reset keeps the hold', 'cpp', '  m_holding = false;\n  m_heldPts = 0;', '  m_heldPts = 0;'),
    ('Disable ignored', 'cpp', '  m_disabled = true;\n  m_ledger.clear();', '  m_ledger.clear();'),
    ('no expiry', 'cpp', 'if (m_holding && nowMs - m_heldSinceMs > MAX_HOLD_MS)', 'if (false)'),
    ('exact label match only', 'cpp',
     'return queued >= pts - PTS_TOLERANCE_US && queued <= pts + PTS_TOLERANCE_US;',
     'return queued == pts;'),
    ('Apply hands over the second picture first', 'h',
     '    handOver(result.emit[0].source, result.emit[0].pts);\n'
     '    if (result.count > 1)\n'
     '      keep(result.emit[1].source, result.emit[1].pts, true);',
     '    if (result.count > 1)\n    {\n'
     '      handOver(result.emit[1].source, result.emit[1].pts);\n'
     '      keep(result.emit[0].source, result.emit[0].pts, true);\n    }\n'
     '    else\n      handOver(result.emit[0].source, result.emit[0].pts);'),
]

# (name, ext, old, new, expected_fail_substr)
GAP_MUTATIONS = [
    ('gap default lowered to 15 ms', 'h',
     'static constexpr int64_t DEFAULT_GAP_US = 30000;',
     'static constexpr int64_t DEFAULT_GAP_US = 15000;',
     'missing file default gapUs == 30000'),
    ('gap default guard switched to correct', 'h',
     'GuardMode guard = GuardMode::WATCH;',
     'GuardMode guard = GuardMode::CORRECT;',
     'missing file default guard == watch'),
    ('high-fps cutoff raised to 60 fps', 'cpp',
     'return (q < 30) || (q == 30 && rem == 0);',
     'return (q < 60) || (q == 60 && rem == 0);',
     '30.001 > 30'),
    ('unknown fps enables gap', 'cpp',
     'm_gateReason = "unknown_fps";',
     'm_gapActive = true; m_effectiveGapUs = m_options.gapUs; m_gateReason = "active";',
     'unknown_fps gap off, watch on'),
    ('HEVC IDR_N_LP omitted from IRAP classifier', 'cpp',
     'if (nalType >= 16 && nalType <= 21)',
     'if (nalType >= 16 && nalType <= 19)',
     'HEVC len4 IDR_N_LP(20)'),
    ('failed queue advances lastInputNs', 'cpp',
     '++m_stats.inputQueueFailures;',
     '++m_stats.inputQueueFailures; m_lastInputNs += 10000000LL;',
     'at 31ms after 139ms released'),
    ('ledger overflow misclassified as invented', 'cpp',
     'if (inEvictedRange)',
     'if (false && inEvictedRange)',
     'evicted PTS classified as LOST_COVERAGE, NOT invented'),
    ('Reset leaks prevOutPts across epoch', 'cpp',
     'm_hasPrevOut = false;\n  m_prevOutPts = 0;',
     '// leaked m_hasPrevOut and m_prevOutPts',
     'backward seek after Reset is NOT descending'),
    ('invented label detection disabled', 'cpp',
     'cls = OutputClass::INVENTED;',
     'cls = OutputClass::NORMAL;',
     'timing-run expected invented=6'),
    ('backwards-clock bypass omitted', 'cpp',
     'if (elapsedNs < 0)',
     'if (false && elapsedNs < 0)',
     'R3 backwards clock returns hold=false'),
    ('non-keyframe arrival does not cancel pending hold', 'cpp',
     'CancelPendingHold("non_keyframe", nowNs, cancelOut);',
     '// omitted non_keyframe cancel',
     'non-kf cancel record exact'),
]


def build_reorder(src, binary):
    subprocess.run([CXX, '-std=c++17', '-O1', '-I' + src, os.path.join(HERE, 'test_reorder.cpp'),
                    os.path.join(src, 'MediaCodecOutputReorder.cpp'), '-o', binary], check=True)


def build_gap(src, binary):
    subprocess.run([CXX, '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-I' + src,
                    os.path.join(HERE, 'test_keyframe_gap.cpp'),
                    os.path.join(src, 'MediaCodecKeyframeGap.cpp'), '-o', binary], check=True)


SUMMARY = re.compile(r'(\d+) checks, (\d+) failed$', re.M)


def expect_fail(name, cmd, expected_substr=None):
    """The tests must run to the end and report failed checks (exit 1). A crash, a missing fixture
    or any other error is not a valid control result."""
    run = subprocess.run(cmd, capture_output=True, text=True)
    combined = run.stdout + '\n' + run.stderr
    summary = SUMMARY.search(run.stdout)
    first = next((l for l in combined.splitlines() if l.startswith('FAIL')), '')
    if run.returncode == 0:
        print('CONTROL PASSED (bad):', name)
        return False
    if run.returncode != 1 or not summary or int(summary.group(2)) == 0 or not first:
        print('CONTROL BROKEN (exit %d, no failed-check summary):' % run.returncode, name)
        print(combined[-400:])
        return False
    if expected_substr and expected_substr not in combined:
        print('CONTROL FAILED FOR WRONG REASON:', name, 'expected:', expected_substr)
        print(combined[-400:])
        return False
    print('control fails as it should:', name, '--', first[:120])
    return True


def expect_recount_fail(name, log_path, expected_substr, extra_args=None):
    run = subprocess.run(['python3', RECOUNT, log_path] + (extra_args or []),
                         capture_output=True, text=True)
    if run.returncode == 0:
        print('RECOUNT CONTROL PASSED (bad):', name)
        return False
    try:
        data = json.loads(run.stdout)
    except Exception:
        print('RECOUNT CONTROL BROKEN (invalid JSON):', name, run.stdout[-200:], run.stderr[-200:])
        return False
    if data.get('ok', True):
        print('RECOUNT CONTROL REPORTED ok=true (bad):', name)
        return False
    if expected_substr not in run.stdout:
        print('RECOUNT CONTROL FAILED FOR WRONG REASON:', name, 'expected:', expected_substr)
        print(run.stdout[-400:])
        return False
    print('recount control fails as it should:', name, '-- matched', repr(expected_substr))
    return True


def run_gap_controls(src, tmp):
    ok = True
    # 1. C++ mutation controls on MediaCodecKeyframeGap.{h,cpp}
    for i, (name, ext, old, new, expected_substr) in enumerate(GAP_MUTATIONS):
        work = os.path.join(tmp, 'gm%d' % i)
        os.mkdir(work)
        for f in ('MediaCodecKeyframeGap.h', 'MediaCodecKeyframeGap.cpp'):
            shutil.copy(os.path.join(src, f), work)
        path = os.path.join(work, 'MediaCodecKeyframeGap.' + ext)
        text = open(path).read()
        if text.count(old) != 1:
            sys.exit('gap mutation target for "%s" not found exactly once' % name)
        open(path, 'w').write(text.replace(old, new))
        binary = os.path.join(work, 't')
        build_gap(work, binary)
        ok &= expect_fail('gap: ' + name, [binary, FIXTURES], expected_substr)

    # 2. Emit clean lifecycle, real-fixture, and overflow-ambiguity logs from real production code
    real_gap = os.path.join(tmp, 'real_gap')
    build_gap(src, real_gap)
    fdbg = os.path.join(tmp, 'fixture-dbg')
    os.mkdir(fdbg)
    lc_path = os.path.join(tmp, 'cancelled-lifecycle.log')
    ovf_path = os.path.join(tmp, 'overflow-ambiguity.log')
    subprocess.run([
        real_gap, FIXTURES,
        '--emit-cancel-debug-log', lc_path,
        '--emit-fixture-debug-dir', fdbg,
        '--emit-overflow-debug-log', ovf_path,
    ], check=True, stdout=subprocess.DEVNULL)

    # 3. Whole-log, session-boundary, chronology, cancellation, and counter recount controls
    lc_txt = open(lc_path).read()
    lc_lines = lc_txt.splitlines()
    recount_mutations = [
        ('empty log', '', 'no sessions found in log'),
        ('missing sid on all records', lc_txt.replace(' sid=lc1', ''), 'missing sid'),
        ('missing open record', '\n'.join(l for l in lc_lines if 'mtk_gap open' not in l) + '\n', 'before mtk_gap open'),
        ('missing dispose record', '\n'.join(l for l in lc_lines if 'mtk_gap dispose' not in l) + '\n', 'dispose_count=0'),
        ('duplicate open record', lc_lines[0] + '\n' + lc_txt, 'duplicate mtk_gap open'),
        ('non-contiguous seq', lc_txt.replace(' seq=2 ', ' seq=999999 ', 1), 'seq=999999 != expected 2'),
        ('queue return before entry',
         lc_txt.replace('enter_ns=138000000 ret_ns=139000000', 'enter_ns=138000000 ret_ns=137000000'),
         'ret_ns=137000000 < enter_ns=138000000'),
        ('log_failed=1 rejected', lc_txt.replace('log_failed=0', 'log_failed=1'), 'log_failed=1'),
        ('missing kf_cancel record', '\n'.join(l for l in lc_lines if 'kf_cancel' not in l) + '\n', 'dispose mismatch cancelled_holds'),
        ('tampered kf_cancel elapsed_ns', lc_txt.replace('elapsed_ns=5000000', 'elapsed_ns=0', 1), 'kf_cancel elapsed_ns=0'),
        ('tampered gap_enter_ns', lc_txt.replace('gap_enter_ns=32000000', 'gap_enter_ns=99999999', 1), 'gap_enter_ns'),
    ]
    for i, (name, body, substr) in enumerate(recount_mutations):
        p = os.path.join(tmp, 'rc%d.log' % i)
        open(p, 'w').write(body)
        ok &= expect_recount_fail('recount: ' + name, p, substr)

    # 4. Full-history eviction ambiguity & missing-record controls on real fixture debug log
    ok &= expect_recount_fail('recount: overflow eviction ambiguity', ovf_path, 'full_history_disagreements=1')

    c1_path = os.path.join(fdbg, 'gap-control-1.debug.log')
    c1_lines = open(c1_path).read().splitlines()
    q_idx = next(i for i, l in enumerate(c1_lines) if 'mtk_gap_dbg q ' in l and 'seq=100 ' in l)
    p_miss_q = os.path.join(tmp, 'miss_q.log')
    open(p_miss_q, 'w').write('\n'.join(c1_lines[:q_idx] + c1_lines[q_idx + 1:]) + '\n')
    ok &= expect_recount_fail('recount: missing q row in gap-control-1', p_miss_q, 'q seq=101 != expected 100')

    o_idx = next(i for i, l in enumerate(c1_lines) if 'mtk_gap_dbg out ' in l and 'seq=100 ' in l)
    p_miss_o = os.path.join(tmp, 'miss_out.log')
    open(p_miss_o, 'w').write('\n'.join(c1_lines[:o_idx] + c1_lines[o_idx + 1:]) + '\n')
    ok &= expect_recount_fail('recount: missing out row in gap-control-1', p_miss_o, 'out seq=101 != expected 100')

    ok &= expect_recount_fail('recount: positive control rejected under --require-clean',
                              c1_path, 'require_clean failed', ['--require-clean'])
    return ok


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    src = os.path.join(sys.argv[1], 'xbmc/cores/VideoPlayer/DVDCodecs/Video')
    if not os.path.exists(os.path.join(src, 'MediaCodecOutputReorder.cpp')):
        sys.exit(src + ' has no MediaCodecOutputReorder.cpp; is patch 0001 applied?')

    ok = True
    with tempfile.TemporaryDirectory() as tmp:
        real = os.path.join(tmp, 'real')
        build_reorder(src, real)
        ok &= expect_fail('behaviour before the fix (--passthrough)', [real, FIXTURES, '--passthrough'])

        for i, (name, ext, old, new) in enumerate(REORDER_MUTATIONS):
            work = os.path.join(tmp, 'm%d' % i)
            os.mkdir(work)
            for f in ('MediaCodecOutputReorder.h', 'MediaCodecOutputReorder.cpp'):
                shutil.copy(os.path.join(src, f), work)
            path = os.path.join(work, 'MediaCodecOutputReorder.' + ext)
            text = open(path).read()
            if text.count(old) != 1:
                sys.exit('mutation target for "%s" not found exactly once' % name)
            open(path, 'w').write(text.replace(old, new))
            build_reorder(work, os.path.join(work, 't'))
            ok &= expect_fail(name, [os.path.join(work, 't'), FIXTURES])

        # omission: a fixture cut just before the first filmed event must fail, not pass vacuously
        cut = os.path.join(tmp, 'cut')
        os.mkdir(cut)
        lines = open(os.path.join(FIXTURES, 'filmed-run.txt')).read().splitlines(True)
        at = next(i for i, l in enumerate(lines) if l.rstrip().endswith(' O 12 112324000'))
        open(os.path.join(cut, 'filmed-run.txt'), 'w').writelines(lines[:at])
        shutil.copy(os.path.join(FIXTURES, 'timing-run.txt'), cut)
        ok &= expect_fail('fixture cut before the first filmed event', [real, cut])

        if os.path.exists(os.path.join(src, 'MediaCodecKeyframeGap.cpp')):
            ok &= run_gap_controls(src, tmp)
        else:
            print('MediaCodecKeyframeGap.cpp not present (patch 0002 not applied); skipping keyframe-gap controls.')

    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
