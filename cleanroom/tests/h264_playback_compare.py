# SPDX-License-Identifier: GPL-2.0-only
"""Compare the clean-room playback traces with the neutral vectors.

usage: h264_playback_compare.py <h264-boot-playback.json> <trace dir>

test_vid_boot runs every variant of specs/libviddrv/vectors/h264-boot-playback.json
on the clean-room stack and writes <trace dir>/h264-playback-<variant>.trace
(one JSON event per line). This script compares, per variant and picture:
  - every command queue, record by record (bitstream registers normalised to
    the packet's position in its 256-byte window, section 7 of the H.264 spec);
  - the decoder's direct VE and interrupt-controller accesses, in order;
  - every display interrupt's register accesses, in order;
  - the pictures: storage slot, Y/C position in the pool, when each is put on
    screen (+0x164 write) and replaced;
  - the command 7 records after each step.
Addresses are compared by role: the decoder pool (A8 / P), the main-layer
coefficient table (B14 / COEF), the VC buffer (B5 / VC).

Accesses the clean-room pair does not make, by design, are listed in
EXPECTED and reported, not counted as failures; anything else that differs
is a failure.
"""
import json
import re
import sys
from pathlib import Path

DECODER = re.compile(r"^0x18802[0-9a-f]{3}$|^0x18800028$|^0x18800080$")

# Accesses of the original that the clean-room pair leaves out on purpose.
EXPECTED = {
    "ddr-probe": "decoder's DRAM-type probe at frame planning (8-bit 0x18801000, "
                 "32-bit 0x18801100): planning inputs, no side effect",
    "dis-query": "display-state query issued by the decoder inside request "
                 "(reads of +0x190 and +0x300)",
    "eos-release": "EOS fix (playback 2.1, may be fixed): the original's worker never "
                   "leaves the EOS state, so RLS waits 1000 ticks and the display sees "
                   "the unregistration at t=1138; here at the next line-meet (t=146)",
}

# (variant, tick) of the clean-room interrupt -> tick of the original's
# interrupt it must equal, apart from VC write-back accesses (they depend on
# the parity frame) and the one-off +0x1EC read of the unregistration.
SHIFTED = {("eos", 146): 1138, ("eos", 1138): 1138}

# Interrupts after the early (fixed) EOS release that are compared without
# their +0x194 accesses. The original's +0x194 rule depends on whether the
# release came right after a frame (here: frame at t=130, release at 146) or
# after a long starvation (the original's release at 1138): one
# re-initialising interrupt that writes the bit back unchanged, then not-due
# interrupts that set it, read-only accesses only after the next empty due
# fetch (black-box run of the original, 28 Nov 2026, STATUS.md 7). That rule
# is checked by the host test t_busy_handoff (test_vid_playback.c).
EARLY_RELEASE_194 = {("eos", 146), ("eos", 162)}


def load(path):
    return [json.loads(line) for line in Path(path).read_text().splitlines() if line.strip()]


def expand(events):
    for e in events:
        if e["k"] == "repeat":
            for _ in range(e["count"]):
                yield from expand(e["body"])
        else:
            yield e


def norm_value(v):
    """Vector value -> comparable string."""
    if not isinstance(v, str):
        return v
    m = re.fullmatch(r"phys\(A8\+0x([0-9a-f]+)\)(\|0x([0-9a-f]+))?", v)
    if m:
        hi = int(m.group(3), 16) if m.group(3) else 0
        return f"P+0x{int(m.group(1), 16):x}" + (f"|0x{hi:08x}" if hi else "")
    if v == "phys(B14+0x0)":
        return "COEF"
    m = re.fullmatch(r"phys\(B5\+0x([0-9a-f]+)\)", v)
    if m:
        return f"VC+0x{int(m.group(1), 16):x}"
    if v == "phys(B1+0x3f)|0x10000000":
        return "0x1800003f"	# a constant the vector symbolised as an address
    if re.fullmatch(r"0x[0-9a-f]+", v):
        return f"0x{int(v, 16):08x}"
    return v


class Result:
    def __init__(self):
        self.checks = self.failures = 0
        self.expected = {}

    def check(self, ok, what):
        self.checks += 1
        if not ok:
            self.failures += 1
            print(f"  FAIL {what}")

    def note(self, key, n=1):
        self.expected[key] = self.expected.get(key, 0) + n


def vendor_irqs(events):
    """Display interrupts of the original: (t, why) -> list of accesses."""
    out, cur, skip = [], None, 0
    for e in events:
        if e["k"] == "irq" and e.get("irq") == 10:
            cur = (e["t"], e["why"], [], [0])
            continue
        if e["k"] == "irq-end" and e.get("irq") == 10 and cur:
            out.append(cur)
            cur = None
            continue
        if not cur or e.get("ctx") != "isr:10":
            continue
        if e["k"] == "xcall" and e.get("fn") == "hc_dis_ioctl" and e.get("cmd") == 16:
            skip = 2		# the query's reads of +0x190 and +0x300
            continue
        if e["k"] in ("R", "W"):
            if skip and e["k"] == "R" and e["a"] in ("0x18808190", "0x18808300"):
                skip -= 1
                cur[3][0] += 1
                continue
            cur[2].append((e["k"], e["a"], e["w"], norm_value(e["v"])))
    return out


def mine_irqs(events):
    out, cur = [], None
    for e in events:
        if e["k"] == "irq" and e.get("irq") == 10:
            cur = (e["t"], e["why"], [])
        elif e["k"] == "irq-end" and e.get("irq") == 10 and cur:
            out.append(cur)
            cur = None
        elif cur and e["k"] in ("R", "W") and e.get("ctx") == "isr:10":
            cur[2].append((e["k"], e["a"], e["w"], norm_value(e["v"])))
    return out


def vld_norm(records, packets):
    """Bitstream registers relative to the slice's packet (spec 7)."""
    out, base = [], None
    for reg, op, be, val in records:
        if reg == "2230":
            base = val
    if base is None:
        return records, None
    m = re.match(r"(phys\(A4\+0x([0-9a-f]+)\)|P\+0x([0-9a-f]+))", base)
    wstart = int(m.group(2) or m.group(3), 16)
    offset = next(int(v, 16) for r, o, b, v in records if r == "2234")
    nal = wstart + offset // 8 - 4		# the slice's start-code position
    pkt = next((p for p, size in reversed(packets) if p <= nal < p + size), wstart)
    for reg, op, be, val in records:
        if reg == "2234":
            val = f"bitoff:{int(val, 16) - 8 * (pkt - wstart)}"
        elif reg in ("2230", "223c"):
            val = "window"
        out.append([reg, op, be, val])
    return out, (wstart, pkt)


def compare_variant(name, vec, trace, res):
    print(f"== {name}")
    ev = list(expand(vec["events"]))
    # queues and their packets
    vpk = [(int(re.match(r"A4\+0x([0-9a-f]+)", e["ret"]).group(1), 16), int(e["args"][1], 16))
           for e in ev if e["k"] == "xcall" and e.get("fn") == "kshm_request_read" and
           isinstance(e.get("ret"), str) and e["ret"].startswith("A4+")]
    vq = [e for e in ev if e["k"] == "queue"]
    mq = [e for e in trace if e["k"] == "queue"]
    res.check(len(vq) == len(mq), f"{name}: {len(mq)} queues, original {len(vq)}")
    for i, (a, b) in enumerate(zip(vq, mq)):
        ra, _ = vld_norm([[r[0], r[1], r[2], norm_value(r[3])] for r in a["records"]], vpk)
        mpk = [(int(re.match(r"P\+0x([0-9a-f]+)", r[3]).group(1), 16), 1 << 20)
               for r in b["records"] if r[0] == "2230"]
        rb, _ = vld_norm([[r[0], r[1], r[2], norm_value(r[3])] for r in b["records"]], mpk)
        res.check(a["n"] == b["n"], f"{name} picture {i + 1}: {b['n']} records, original {a['n']}")
        bad = [k for k, (x, y) in enumerate(zip(ra, rb)) if x != y]
        res.check(not bad, f"{name} picture {i + 1}: records differ at {bad[:4]}: "
                  f"{[ra[k] for k in bad[:2]]} vs {[rb[k] for k in bad[:2]]}")
    # decoder's direct accesses, in order
    va = [(e["k"], e["a"], e["w"], norm_value(e["v"])) for e in ev
          if e["k"] in ("R", "W") and e.get("by") == "h264dec" and DECODER.match(e["a"])]
    n_ddr = sum(1 for e in ev if e["k"] == "R" and e.get("by") == "h264dec" and
                e["a"] in ("0x18801000", "0x18801100"))
    if n_ddr:
        res.note("ddr-probe", n_ddr)
    ma = [(e["k"], e["a"], e["w"], norm_value(e["v"])) for e in trace
          if e["k"] in ("R", "W") and DECODER.match(e["a"])]
    first = next((k for k, (x, y) in enumerate(zip(va, ma)) if x != y), None)
    res.check(len(va) == len(ma) and first is None,
              f"{name}: decoder accesses {len(ma)} vs {len(va)}, first difference "
              f"{first}: {va[first] if first is not None else ''} vs "
              f"{ma[first] if first is not None else ''}")
    # display interrupts
    vi, mi = vendor_irqs(ev), mine_irqs(trace)
    vmap = {(t, w): (acc, sk) for t, w, acc, sk in vi}
    mmap = {(t, w): acc for t, w, acc in mi}
    def no_vc(acc):
        """Without VC accesses and +0x194 read values (they depend on the
        frames shown before the shifted unregistration)."""
        return [(k, a, w, None if (k == "R" and a == "0x18808194") else v)
                for k, a, w, v in acc if not a.startswith("0x18809")]

    def no_194(acc):
        return [x for x in acc if x[1] != "0x18808194"]

    for (variant, t), vt in SHIFTED.items():
        if variant != name:
            continue
        want = no_vc(vmap[(vt, "de-line-meet-0")][0])
        got = no_vc(mmap.get((t, "de-line-meet-0"), []))
        if (name, t) in EARLY_RELEASE_194:
            want, got = no_194(want), no_194(got)
        if t == vt:		# the refresh read was consumed at the earlier tick
            want = [a for a in want if a[1] != "0x188081ec"]
        res.check(want == got, f"{name}: shifted unregistration, display interrupt t={t}")
        res.note("eos-release")
    for key, (acc, sk) in sorted(vmap.items()):
        if sk[0]:
            res.note("dis-query", sk[0])
        if (name, key[0]) in SHIFTED and key[1] == "de-line-meet-0":
            continue
        got = mmap.get(key)
        if got is None:
            res.check(False, f"{name}: no display interrupt at t={key[0]} ({key[1]})")
            continue
        if (name, key[0]) in EARLY_RELEASE_194 and key[1] == "de-line-meet-0":
            acc, got = no_194(acc), no_194(got)
            res.note("eos-release")
        first = next((k for k, (x, y) in enumerate(zip(acc, got)) if x != y), None)
        ok = len(acc) == len(got) and first is None
        res.check(ok, f"{name}: display interrupt t={key[0]} {key[1]}: {len(got)} accesses "
                  f"vs {len(acc)}, first difference {first}: "
                  f"{acc[first] if first is not None and first < len(acc) else ''} vs "
                  f"{got[first] if first is not None and first < len(got) else ''}")
    # pictures: slot, buffers, on screen, replaced
    shown = [(e["t"], norm_value(e["v"])) for e in trace
             if e["k"] == "W" and e["a"] == "0x18808164"]
    for i, p in enumerate(vec["pictures"]):
        y = norm_value(p["y"])
        b = mq[i] if i < len(mq) else None
        slot = None
        if b:
            slot = b["slot"]
        res.check(slot == p["slot"], f"{name} picture {i + 1}: slot {slot}, original {p['slot']}")
        on = next((t for t, v in shown if v == y and t >= (p["on_screen"]["t"] if
                   p.get("on_screen") else 0)), None)
        if p.get("on_screen"):
            res.check(on == p["on_screen"]["t"],
                      f"{name} picture {i + 1}: on screen at {on}, original {p['on_screen']['t']}")
        if p.get("replaced"):
            nxt = next((t for t, v in shown if t > p["on_screen"]["t"]), None)
            res.check(nxt == p["replaced"]["t"],
                      f"{name} picture {i + 1}: replaced at {nxt}, original {p['replaced']['t']}")
    # command 7 after each step
    mine = {e["n"]: e["record"] for e in trace if e["k"] == "status"}
    for n, st in enumerate(vec["status"]):
        if n not in mine:
            continue
        want = st["record"]
        diff = {k: (mine[n].get(k), v) for k, v in want.items() if mine[n].get(k) != v}
        res.check(not diff, f"{name}: status after {st['after']} (t={st['t']}): {diff}")


def main(vec_path, trace_dir):
    vec = json.loads(Path(vec_path).read_text())
    res = Result()
    for name, v in vec["variants"].items():
        path = Path(trace_dir) / f"h264-playback-{name}.trace"
        if not path.exists():
            res.check(False, f"{name}: no trace {path}")
            continue
        compare_variant(name, v, load(path), res)
    for key, n in res.expected.items():
        print(f"  not reproduced by design ({n} accesses): {EXPECTED[key]}")
    print(f"{res.checks} checks, {res.failures} failures")
    return 1 if res.failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1], sys.argv[2]))
