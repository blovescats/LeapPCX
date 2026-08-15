#!/usr/bin/env python3
"""
trace_diff.py  -  Semantic divergence finder for ARCompact execution traces.

Walks two trace files in lockstep and identifies genuine CPU divergences,
filtering out timing-sensitive branch detours (busy-waits, MMIO polls, etc.).

Accepted trace line formats:
  XXXXXXXX: <disassembly>           <- instruction line (parsed)
  XXXXXXXX XXXXXXXX XXXXXXXX ...    <- register dump (attached to next instr)
  blank / other                     <- silently skipped

Usage:
  python trace_diff.py <trace_a> <trace_b> [options]

Examples:
  python trace_diff.py mame.txt leappcx.txt
  python trace_diff.py mame.txt leappcx.txt --hide-detours --context 8
  python trace_diff.py mame.txt leappcx.txt --verbose --max-show 80
  python trace_diff.py mame.txt leappcx.txt --max-scan 2000000 --confirm 5
"""

import sys
import re
import argparse
import collections

# -- Regexes ------------------------------------------------------------------

RE_INSTR  = re.compile(r'^([0-9A-Fa-f]{8}):\s+(.*)$')
# Regdump: two or more 8-hex-digit words separated by single spaces
RE_REGDMP = re.compile(r'^[0-9A-Fa-f]{8}(?:\s+[0-9A-Fa-f]{8})+\s*$')

# -- File reader ---------------------------------------------------------------

def iter_instrs(path):
    """
    Yield (file_lineno, pc_int, raw_instr_line, regdump_or_None) for every
    instruction line.  Register-dump lines immediately preceding an instruction
    are attached to it; all other non-instruction lines are silently discarded.
    """
    pending_regdump = None
    with open(path, 'r', errors='replace') as fh:
        for lineno, raw in enumerate(fh, 1):
            line = raw.rstrip()
            if not line:
                continue
            m = RE_INSTR.match(line)
            if m:
                pc_int = int(m.group(1), 16)
                rd = pending_regdump
                pending_regdump = None
                yield lineno, pc_int, line, rd
            elif RE_REGDMP.match(line):
                pending_regdump = line   # attach to next instruction
            # else: skip (comments, headers, etc.)


# -- Push-back iterator --------------------------------------------------------

class PushbackIter:
    """Wraps iter_instrs() and allows returning items to the front of the stream."""

    def __init__(self, path):
        self._it  = iter_instrs(path)
        self._buf = collections.deque()

    def __iter__(self):
        return self

    def __next__(self):
        return self._buf.popleft() if self._buf else next(self._it)

    def push_back_many(self, items):
        """Push a list of items back to the front (preserving order)."""
        for item in reversed(items):
            self._buf.appendleft(item)


# -- Reconvergence search ------------------------------------------------------

def find_reconvergence(buf_a, buf_b, it_a, it_b, max_scan):
    """
    Find the earliest PC that appears in both divergence buffers.
    Reads from it_a / it_b (extending the buffers in place) until a shared PC
    is found or max_scan instructions per side have been scanned.

    Returns (first_idx_in_buf_a, first_idx_in_buf_b) for that PC, or None.

    The returned indices are the FIRST occurrence of that PC in each buffer,
    which minimises the reported detour size.
    """
    # Seed seen-sets from already-buffered items
    seen_a = {}   # pc_int -> first index in buf_a
    seen_b = {}
    for i, (_, pc, _, _) in enumerate(buf_a):
        seen_a.setdefault(pc, i)
    for i, (_, pc, _, _) in enumerate(buf_b):
        seen_b.setdefault(pc, i)

    # Immediate hit?
    for pc, ia in seen_a.items():
        if pc in seen_b:
            return ia, seen_b[pc]

    steps_a = steps_b = 0
    ea = eb = False

    while not (ea and eb):
        if not ea and steps_a < max_scan:
            item = next(it_a, None)
            if item is None:
                ea = True
            else:
                buf_a.append(item)
                pc = item[1]
                ia = seen_a.setdefault(pc, len(buf_a) - 1)
                if pc in seen_b:
                    return ia, seen_b[pc]
                steps_a += 1
        else:
            ea = True

        if not eb and steps_b < max_scan:
            item = next(it_b, None)
            if item is None:
                eb = True
            else:
                buf_b.append(item)
                pc = item[1]
                ib = seen_b.setdefault(pc, len(buf_b) - 1)
                if pc in seen_a:
                    return seen_a[pc], ib
                steps_b += 1
        else:
            eb = True

    return None   # no reconvergence within budget


def verify_sync(buf_a, buf_b, ia, ib, it_a, it_b, n):
    """
    Check that buf_a[ia..ia+n-1] and buf_b[ib..ib+n-1] have identical PCs.
    Extends the buffers as needed by pulling from the iterators.
    Returns True if all n pairs match, False otherwise.
    """
    for c in range(n):
        while len(buf_a) <= ia + c:
            item = next(it_a, None)
            if item is None:
                return False
            buf_a.append(item)
        while len(buf_b) <= ib + c:
            item = next(it_b, None)
            if item is None:
                return False
            buf_b.append(item)
        if buf_a[ia + c][1] != buf_b[ib + c][1]:
            return False
    return True


# -- Formatting helpers --------------------------------------------------------

W = 76   # output width

def fmt(item, w=W):
    """Format an instruction item for display, truncating if needed."""
    line = item[2]
    rd   = item[3]
    if rd:
        return f"  [{rd}]\n    {line[:w]}"
    return f"    {line[:w]}"

def hline(ch='='):
    return ch * W

def print_block(label, items, max_show, ellipsis=True):
    """Print up to max_show items from a divergence buffer."""
    count = len(items)
    show  = min(count, max_show)
    print(f"  -- {label} ({count} instrs)"
          + (f"  [showing first {max_show}]" if count > max_show else "") + " --")
    for item in items[:show]:
        print(fmt(item))
    if ellipsis and count > max_show:
        print(f"    ... ({count - max_show} more, use --max-show to see more)")


# -- Main comparison loop ------------------------------------------------------

def compare(path_a, path_b, max_scan, ctx_size, confirm, verbose,
            hide_detours, max_show, detour_threshold):
    """
    Walk both traces in lockstep.  On PC mismatch, search for reconvergence
    and classify as timing detour (short, confirmed) or real divergence.
    Permanent (unrecoverable) divergences print full context then stop.
    """
    it_a = PushbackIter(path_a)
    it_b = PushbackIter(path_b)
    cur_a = next(it_a, None)
    cur_b = next(it_b, None)

    synced  = 0
    detours = 0
    divs    = 0
    # Rolling context of the last ctx_size synced instruction pairs
    ctx = collections.deque(maxlen=ctx_size)

    label_a = path_a
    label_b = path_b

    # -- lockstep loop --------------------------------------------------------
    while cur_a is not None and cur_b is not None:
        la, pc_a, _, _ = cur_a
        lb, pc_b, _, _ = cur_b

        if pc_a == pc_b:
            ctx.append((cur_a, cur_b))
            synced += 1
            cur_a = next(it_a, None)
            cur_b = next(it_b, None)
            continue

        # -- divergence detected ----------------------------------------------
        div_la, div_lb = la, lb
        buf_da = [cur_a]   # A's divergence buffer (starts with mismatch)
        buf_db = [cur_b]   # B's divergence buffer
        cur_a = cur_b = None

        result = find_reconvergence(buf_da, buf_db, it_a, it_b, max_scan)

        # -- PERMANENT divergence ---------------------------------------------
        if result is None:
            divs += 1
            print(f"\n{hline()}")
            print(f"PERMANENT DIVERGENCE #{divs}  "
                  f"synced={synced:,}  A:L{div_la}  B:L{div_lb}")
            if ctx:
                last_a, last_b = ctx[-1]
                print(f"  Last synced PC : {last_a[1]:08X}")
                print(f"\n  Context - last {len(ctx)} synced instructions (A shown):")
                for ca, _ in ctx:
                    print(fmt(ca))
            print(f"\n  A diverges from [{label_a}]  L{div_la}:")
            print_block("A", buf_da, max_show)
            print(f"\n  B diverges from [{label_b}]  L{div_lb}:")
            print_block("B", buf_db, max_show)
            print(f"\n  No reconvergence found within {max_scan:,} instructions per side.")
            print(f"\n{hline()}")
            print(f"STOPPED AT PERMANENT DIVERGENCE  "
                  f"synced={synced:,}  detours={detours}  divs={divs}")
            return

        ia, ib = result
        confirmed = verify_sync(buf_da, buf_db, ia, ib, it_a, it_b, confirm)

        # -- classify ---------------------------------------------------------
        # "Timing detour": one side took a short excursion, confirmed reconvergence.
        # Raise --detour-threshold to capture longer busy-waits as detours.
        is_detour = confirmed and (ia <= detour_threshold or ib <= detour_threshold)

        reconverge_pc = buf_da[ia][1] if ia < len(buf_da) else 0

        if is_detour:
            detours += 1
            if not hide_detours:
                short = "A" if ia < ib else "B"
                print(f"\n{hline()}")
                print(f"TIMING DETOUR #{detours}  "
                      f"A:{ia}x B:{ib}x  "
                      f"A:L{div_la}  B:L{div_lb}  "
                      f"-> {reconverge_pc:08X}  confirmed={confirmed}")
                if verbose:
                    if ia:
                        print_block(f"A-only path", buf_da[:ia], max_show)
                    if ib:
                        print_block(f"B-only path", buf_db[:ib], max_show)
        else:
            divs += 1
            print(f"\n{hline()}")
            print(f"DIVERGENCE BLOCK #{divs}  "
                  f"synced={synced:,}  confirmed={confirmed}")
            print(f"  A: {ia} instrs   B: {ib} instrs   "
                  f"A:L{div_la}  B:L{div_lb}")
            if ia < len(buf_da):
                print(f"  Reconverge at  : {reconverge_pc:08X}  "
                      + buf_da[ia][2][10:60])
            else:
                print(f"  Reconverge at  : {reconverge_pc:08X}  [UNCONFIRMED]")
            if ctx:
                print(f"\n  Context - last {len(ctx)} synced instructions (A shown):")
                for ca, _ in ctx:
                    print(fmt(ca))
            print()
            print_block(f"A path  [{label_a}]", buf_da[:ia], max_show)
            print()
            print_block(f"B path  [{label_b}]", buf_db[:ib], max_show)

        # -- resume from reconvergence point ----------------------------------
        # Push everything from the reconvergence index onwards back into the
        # iterators so the main loop re-processes them in sync mode.
        it_a.push_back_many(buf_da[ia:])
        it_b.push_back_many(buf_db[ib:])
        cur_a = next(it_a, None)
        cur_b = next(it_b, None)

    # -- end of at least one trace ---------------------------------------------
    print(f"\n{hline()}")
    print(f"TRACE COMPARISON COMPLETE")
    print(f"  Synced instructions  : {synced:,}")
    print(f"  Timing detours       : {detours}")
    print(f"  Divergence blocks    : {divs}")

    trailing_a = (1 if cur_a else 0) + sum(1 for _ in it_a)
    trailing_b = (1 if cur_b else 0) + sum(1 for _ in it_b)
    if trailing_a or trailing_b:
        print(f"  Trailing (A only)    : {trailing_a:,}")
        print(f"  Trailing (B only)    : {trailing_b:,}")
    if cur_a is None and cur_b is None:
        print(f"  Both traces ended simultaneously.")
    elif cur_a is None:
        print(f"  Trace A ended first.")
    else:
        print(f"  Trace B ended first.")


# -- CLI -----------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(
        description="ARCompact execution trace divergence finder",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__)

    ap.add_argument("trace_a",
                    help="Trace file A (e.g. MAME)")
    ap.add_argument("trace_b",
                    help="Trace file B (e.g. LeapPCX)")
    ap.add_argument("--max-scan", type=int, default=500_000, metavar="N",
                    help="Max instructions per side to scan when searching for "
                         "reconvergence. Raise if you see false PERMANENT reports. "
                         "(default: 500000)")
    ap.add_argument("--context", type=int, default=6, metavar="N",
                    help="Synced instructions to show before each divergence "
                         "(default: 6)")
    ap.add_argument("--confirm", type=int, default=3, metavar="N",
                    help="Consecutive matching PCs required to confirm "
                         "reconvergence (default: 3)")
    ap.add_argument("--detour-threshold", type=int, default=8, metavar="N",
                    help="Max instructions on the shorter side of a divergence "
                         "for it to be classified as a timing detour (default: 8). "
                         "Raise for longer busy-waits (e.g. 64 or 256).")
    ap.add_argument("--max-show", type=int, default=40, metavar="N",
                    help="Max divergence lines to print per side (default: 40)")
    ap.add_argument("--verbose", "-v", action="store_true",
                    help="Show the instruction lists inside timing detours too")
    ap.add_argument("--hide-detours", action="store_true",
                    help="Suppress timing detour output entirely "
                         "(only show real divergences and PERMANENT stops)")

    args = ap.parse_args()

    compare(
        args.trace_a,
        args.trace_b,
        max_scan          = args.max_scan,
        ctx_size          = args.context,
        confirm           = args.confirm,
        verbose           = args.verbose,
        hide_detours      = args.hide_detours,
        max_show          = args.max_show,
        detour_threshold  = args.detour_threshold,
    )


if __name__ == "__main__":
    main()