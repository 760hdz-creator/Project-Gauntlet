"""Static x86 -> C lifter for Default.xbe.

Usage: python -I recomp/lift.py <default.xbe> <out_dir> [--seeds match.tsv] [--per-file N]

Output in <out_dir>:
  funcs.h        prototypes
  f_NNN.c        lifted functions
  functable.c    sorted VA -> function table for indirect calls
  lift_report.txt unimplemented mnemonics, function count, jump tables
"""
import argparse
import collections
import os
import re
import struct
import sys

import capstone
from capstone import x86_const as X

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
from xbedis import Xbe  # noqa: E402

CODE_SECTIONS = (".text", "D3D", "D3DX", "XGRPH", "DSOUND", "WMVDEC", "XPP")
DATA_SECTIONS = (".rdata", ".data", "D3D", "D3DX", "XGRPH", "DSOUND", "WMVDEC", "XPP", ".XPP&Dat")

R32 = ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi")
R16 = {"ax": "eax", "cx": "ecx", "dx": "edx", "bx": "ebx", "sp": "esp", "bp": "ebp", "si": "esi", "di": "edi"}
R8L = {"al": "eax", "cl": "ecx", "dl": "edx", "bl": "ebx"}
R8H = {"ah": "eax", "ch": "ecx", "dh": "edx", "bh": "ebx"}
CTYPE = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t", 8: "uint64_t"}
STYPE = {1: "int8_t", 2: "int16_t", 4: "int32_t", 8: "int64_t"}
MASK = {1: 0xFF, 2: 0xFFFF, 4: 0xFFFFFFFF}
BITS = {1: 7, 2: 15, 4: 31}

COND = {
    "o": "of", "no": "!of", "b": "cf", "ae": "!cf", "e": "zf", "ne": "!zf",
    "be": "(cf|zf)", "a": "(!cf&&!zf)", "s": "sf", "ns": "!sf", "p": "pf", "np": "!pf",
    "l": "(sf!=of)", "ge": "(sf==of)", "le": "(zf||sf!=of)", "g": "(!zf&&sf==of)",
}
COND_ALIAS = {"c": "b", "nae": "b", "nc": "ae", "nb": "ae", "z": "e", "nz": "ne", "na": "be",
              "nbe": "a", "pe": "p", "po": "np", "nge": "l", "nl": "ge", "ng": "le", "nle": "g"}


IO_RANGES = [(0x000C0A00, 0x000D07E0),   # D3D section (NV2A registers)
             (0x000D3940, 0x000DBD94)]   # DSOUND section (APU registers)
DSOUND_RANGE = IO_RANGES[1]
# DSOUND functions that stay lifted: CRT static initializers (table 0x1061DC..0x1070D0) that only
# store constants into DSOUND globals.
DSOUND_LIFT = {0xDA2BB, 0xDA2C6}


HLE = {}  # va -> name: functions implemented by the runtime instead of lifted
for _line in open(os.path.join(HERE, "hle.txt"), encoding="utf-8"):
    _line = _line.split("#")[0].split()
    if _line:
        HLE[int(_line[0], 16)] = _line[1]

HOOKS = {}  # va -> name: lifted functions that call x86_hook(c, va) on entry (recomp/hooks.txt)
for _line in open(os.path.join(HERE, "hooks.txt"), encoding="utf-8"):
    _line = _line.split("#")[0].split()
    if _line:
        HOOKS[int(_line[0], 16)] = _line[1]


def cond(cc):
    return COND[COND_ALIAS.get(cc, cc)]


class Unsupported(Exception):
    pass


# --------------------------------------------------------------------------- discovery

class Program:
    def __init__(self, xbe):
        self.xbe = xbe
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.md.detail = True
        self.code = [(n, va, rs) for n, va, vs, raw, rs in xbe.sections if n in CODE_SECTIONS]
        self.decoded = {}

    def is_code(self, va):
        return any(sva <= va < sva + rs for _n, sva, rs in self.code)

    def decode(self, va):
        ins = self.decoded.get(va)
        if ins is None:
            buf = self.xbe.read(va, 16)
            ins = next(self.md.disasm(buf, va), None) if buf else None
            self.decoded[va] = ins
        return ins


def jump_table(prog, ins, insns):
    """Recover `jmp [reg*4 + table]`. Returns list of targets or None."""
    op = ins.operands[0]
    if op.type != X.X86_OP_MEM or op.mem.scale != 4 or op.mem.base != 0 or op.mem.index == 0:
        return None
    table = op.mem.disp & 0xFFFFFFFF
    idx_reg = ins.reg_name(op.mem.index)
    # Bound from a preceding `cmp idx, N` + `ja`, possibly through a byte table:
    # cmp r, N / ja def / [movzx r, byte [r + bytetab]] / jmp [r*4 + table]
    limit = None
    bytetab = None
    mask_bound = False
    cur = ins.address
    for _ in range(10):
        prev = None
        for back in range(1, 16):
            p_ = insns.get(cur - back)
            if p_ is not None and p_.address + p_.size == cur:
                prev = p_
                break
        if prev is None:
            break
        cur = prev.address
        ops_ = prev.operands
        if prev.mnemonic == "movzx" and ops_[1].type == X.X86_OP_MEM and                 prev.reg_name(ops_[0].reg) == idx_reg and bytetab is None:
            r = ops_[1].mem.base or ops_[1].mem.index
            bytetab = (ops_[1].mem.disp & 0xFFFFFFFF, prev.reg_name(r))
        elif prev.mnemonic == "cmp" and len(ops_) == 2 and ops_[1].type == X.X86_OP_IMM and                 ops_[0].type == X.X86_OP_REG:
            creg = prev.reg_name(ops_[0].reg)
            if creg == idx_reg or (bytetab is not None and creg == bytetab[1]):
                limit = ops_[1].imm & 0xFFFFFFFF
                break
        elif prev.mnemonic == "and" and len(ops_) == 2 and ops_[1].type == X.X86_OP_IMM and \
                ops_[0].type == X.X86_OP_REG and prev.reg_name(ops_[0].reg) == idx_reg and bytetab is None and \
                (ops_[1].imm & 0xFFFFFFFF) < 256:
            limit = ops_[1].imm & 0xFFFFFFFF   # `and idx, mask` bounds the index (VC6 memcpy/memset tables)
            mask_bound = True
            break
        elif ops_ and ops_[0].type == X.X86_OP_REG and prev.reg_name(ops_[0].reg) == idx_reg and                 prev.mnemonic not in ("cmp", "test", "push") and bytetab is None:
            break  # index register redefined before any bound check
    if bytetab is not None and limit is not None:
        raw = prog.xbe.read(bytetab[0], limit + 1)
        count = max(raw) + 1 if raw else 0
    elif limit is not None:
        count = limit + 1
    else:
        count = None  # unbounded (state machines): take entries that point near the jmp
    targets = []
    for i in range(count if count is not None else 256):
        b = prog.xbe.read(table + 4 * i, 4)
        if len(b) < 4:
            break
        t = struct.unpack("<I", b)[0]
        if count is None and not (ins.address - 0x10000 <= t <= ins.address + 0x10000 and plausible(prog, t)):
            break
        if not prog.is_code(t):
            if count is None:
                break
            if mask_bound:
                targets.append(None)   # masked index: unreachable slot (memcpy tables start with filler)
                continue
            return None
        targets.append(t)
    if not any(t is not None for t in targets):
        return None
    return targets


class Function:
    def __init__(self, start):
        self.start = start
        self.insns = {}       # va -> capstone insn
        self.labels = set()   # va that need a label
        self.tables = {}      # va of jmp -> targets
        self.calls = set()
        self.tails = set()
        self.imms = set()


def discover(prog, start, starts):
    f = Function(start)
    work = [start]
    block = []
    while work:
        va = work.pop()
        block = []
        while va not in f.insns:
            ins = prog.decode(va)
            if ins is None:
                f.insns[va] = None  # invalid -> trap
                break
            f.insns[va] = ins
            block.append(ins)
            m = ins.mnemonic
            nxt = va + ins.size
            if m in ("push", "mov") and ins.operands[-1].type == X.X86_OP_IMM:
                imm = ins.operands[-1].imm & 0xFFFFFFFF
                if imm >= 0x11000 and prog.is_code(imm):
                    f.imms.add(imm)
            if m == "call":
                op = ins.operands[0]
                if op.type == X.X86_OP_IMM:
                    f.calls.add(op.imm & 0xFFFFFFFF)
                va = nxt
                continue
            if m in ("ret", "retf", "hlt", "ud2", "int3", "iretd", "iret"):
                break
            if m == "jmp" or m.startswith("j") or m in ("loop", "loope", "loopne"):
                op = ins.operands[0]
                if op.type == X.X86_OP_IMM:
                    t = op.imm & 0xFFFFFFFF
                    if t != start and t in starts:
                        f.tails.add(t)
                    elif prog.is_code(t):
                        f.labels.add(t)
                        work.append(t)
                    if m == "jmp":
                        break
                    va = nxt
                    continue
                if m == "jmp":
                    targets = jump_table(prog, ins, f.insns)
                    if targets:
                        f.tables[va] = targets
                        for t in targets:
                            if t is None:
                                continue
                            f.labels.add(t)
                            work.append(t)
                    break
            va = nxt
    return f


def find_seeds(prog):
    """Weak seeds: pointers in data that look like function starts."""
    seeds = set()
    for n, va, vs, raw, rs in prog.xbe.sections:
        if n not in DATA_SECTIONS:
            continue
        data = prog.xbe.read(va, rs)
        for o in range(0, len(data) - 3, 4):
            t = struct.unpack_from("<I", data, o)[0]
            if not prog.is_code(t) or t in seeds:
                continue
            p = prog.xbe.read(t - 1, 1)
            p3 = prog.xbe.read(t - 3, 1)
            boundary = (p and p[0] in (0xCC, 0x90, 0xC3)) or (p3 and p3[0] == 0xC2) or t % 16 == 0
            if not boundary:
                # member of a function pointer table (initializer lists, vtables)?
                nb = [struct.unpack_from("<I", data, q)[0] for q in (o - 4, o + 4) if 0 <= q <= len(data) - 4]
                boundary = any(prog.is_code(v) and v >= 0x11000 for v in nb)
            if boundary and plausible(prog, t):
                seeds.add(t)
    return seeds


def is_junk(f):
    for ins in f.insns.values():
        if ins is None or ins.mnemonic in JUNK or ins.mnemonic.startswith(("bnd ", "notrack ", "v")):
            return True
    return False


JUNK = {"aas", "aaa", "daa", "das", "aam", "aad", "in", "out", "insb", "insd", "insw", "outsb", "outsd", "outsw",
        "hlt", "into", "bound", "arpl", "les", "lds", "salc", "iretd", "retf", "ljmp", "lcall", "int1", "sldt",
        "lldt", "clts", "xlatb", "sysret", "syscall", "getsec", "wbinvd", "invd", "cli", "sti"}


def plausible(prog, va):
    """True if `va` decodes like real code for a few instructions."""
    for _ in range(12):
        ins = prog.decode(va)
        if ins is None or ins.mnemonic in JUNK or ins.mnemonic.startswith("bnd ") or ins.mnemonic.startswith("v"):
            return False
        if ins.mnemonic in ("ret", "jmp"):
            return True
        va += ins.size
    return True


# --------------------------------------------------------------------------- emission

class Emitter:
    def __init__(self, prog, func, starts):
        self.prog = prog
        self.f = func
        self.starts = starts
        self.out = []
        self.unimpl = collections.Counter()
        # XDK D3D library code touches NV2A registers: route its memory accesses through the MMIO check.
        self.io = any(lo <= func.start < hi for lo, hi in IO_RANGES)

    # -- operands --
    def addr(self, ins, op):
        m = op.mem
        parts = []
        if m.base:
            parts.append(self.reg_read(ins.reg_name(m.base)))
        if m.index:
            idx = self.reg_read(ins.reg_name(m.index))
            parts.append(f"{idx}*{m.scale}" if m.scale != 1 else idx)
        if m.disp or not parts:
            parts.append(f"0x{m.disp & 0xFFFFFFFF:X}u")
        if m.segment and ins.reg_name(m.segment) == "fs":
            parts.append("c->fs_base")
        elif m.segment and ins.reg_name(m.segment) not in ("ds", "ss", "es", "cs"):
            raise Unsupported(f"segment {ins.reg_name(m.segment)}")
        return "(uint32_t)(" + " + ".join(parts) + ")"

    def stack_based(self, ins, op):
        b = op.mem.base
        return b and ins.reg_name(b) == "esp" and not op.mem.index

    def reg_read(self, r):
        if r in R32:
            return r
        if r in R16:
            return f"(uint16_t){R16[r]}"
        if r in R8L:
            return f"(uint8_t){R8L[r]}"
        if r in R8H:
            return f"(uint8_t)({R8H[r]}>>8)"
        raise Unsupported(f"reg {r}")

    def reg_write(self, r, v):
        if r in R32:
            return f"{r} = (uint32_t)({v});"
        if r in R16:
            b = R16[r]
            return f"{b} = ({b} & 0xFFFF0000u) | (uint16_t)({v});"
        if r in R8L:
            b = R8L[r]
            return f"{b} = ({b} & 0xFFFFFF00u) | (uint8_t)({v});"
        if r in R8H:
            b = R8H[r]
            return f"{b} = ({b} & 0xFFFF00FFu) | ((uint32_t)(uint8_t)({v}) << 8);"
        raise Unsupported(f"reg {r}")

    def read(self, ins, op, size=None):
        size = size or op.size
        if op.type == X.X86_OP_REG:
            return self.reg_read(ins.reg_name(op.reg))
        if op.type == X.X86_OP_IMM:
            return f"({CTYPE[size]})0x{op.imm & MASK[size]:X}u"
        if op.type == X.X86_OP_MEM:
            x = "X" if self.io and not self.stack_based(ins, op) else ""
            return f"RD{size * 8}{x}({self.addr(ins, op)})"
        raise Unsupported("operand")

    def write(self, ins, op, v, size=None):
        size = size or op.size
        if op.type == X.X86_OP_REG:
            return self.reg_write(ins.reg_name(op.reg), v)
        if op.type == X.X86_OP_MEM:
            x = "X" if self.io and not self.stack_based(ins, op) else ""
            return f"WR{size * 8}{x}({self.addr(ins, op)}, ({CTYPE[size]})({v}));"
        raise Unsupported("write operand")

    # -- flag helpers (all emitted; clang removes the dead ones) --
    def flags_logic(self, r, size):
        return f"cf = 0; of = 0; zf = ({r}) == 0; sf = ({r}) >> {BITS[size]}; pf = PARITY({r});"

    def flags_szp(self, r, size):
        return f"zf = ({r}) == 0; sf = ({r}) >> {BITS[size]}; pf = PARITY({r});"

    def emit(self, s):
        self.out.append("    " + s)

    def sync_out(self):
        return "c->eax=eax; c->ecx=ecx; c->edx=edx; c->ebx=ebx; c->esp=esp; c->ebp=ebp; c->esi=esi; c->edi=edi;"

    def sync_in(self):
        return "eax=c->eax; ecx=c->ecx; edx=c->edx; ebx=c->ebx; esp=c->esp; ebp=c->ebp; esi=c->esi; edi=c->edi;"

    def call_target(self, t, ret_va):
        if t in self.starts:
            call = f"f_{t:08X}(c);"
        else:
            call = f"x86_call_indirect(c, 0x{t:X}u);"
        return f"esp -= 4; WR32(esp, 0x{ret_va:X}u); {self.sync_out()} {call} {self.sync_in()}"

    def tail(self, t):
        # Jump to another function: run it with our frame, then return.
        if t in self.starts:
            return f"{self.sync_out()} f_{t:08X}(c); return;"
        return f"{self.sync_out()} x86_call_indirect(c, 0x{t:X}u); return;"

    # -- function --
    def run(self):
        f = self.f
        name = f"f_{f.start:08X}"
        if f.start in HLE or (DSOUND_RANGE[0] <= f.start < DSOUND_RANGE[1] and f.start not in DSOUND_LIFT):
            # Replaced by a host implementation (runtime dispatches on the VA); see recomp/hle.txt.
            # DSOUND is HLE'd at the API level: a DSOUND function the runtime does not implement
            # fails loudly instead of running the library on fake objects.
            return (f"/* HLE: {HLE.get(f.start, 'DSOUND internal')} */\n"
                    f"void {name}(X86Context *c) {{ x86_hle(c, 0x{f.start:X}u); }}")
        self.out.append(f"void {name}(X86Context *c) {{")
        if os.environ.get("GT_LIFT_FNCOUNT") == "1":   # debug lifts only: per-function call counts (runtime gt_fncount)
            self.emit(f"gt_fncount(0x{f.start:X}u);")
        if f.start in HOOKS:
            self.emit(f"x86_hook(c, 0x{f.start:X}u);  /* {HOOKS[f.start]} */")
        self.emit("uint32_t eax=c->eax, ecx=c->ecx, edx=c->edx, ebx=c->ebx, esp=c->esp, ebp=c->ebp, esi=c->esi, edi=c->edi;")
        self.emit("uint8_t cf=0, zf=0, sf=0, of=0, pf=0; (void)pf;")
        order = sorted(f.insns)
        if order[0] != f.start:
            self.emit(f"goto L_{f.start:08X};")
        prev_end = None
        for va in order:
            ins = f.insns[va]
            if prev_end is not None and prev_end != va:
                # Gap: previous instruction falls through into undiscovered bytes? No: gaps only
                # follow terminators, so nothing to do.
                pass
            self.out.append(f"L_{va:08X}:;")
            if ins is None:
                self.emit(f"{self.sync_out()} x86_unimpl(c, 0x{va:X}u, \"invalid opcode\"); return;")
                prev_end = None
                continue
            try:
                self.insn(ins)
            except Unsupported as e:
                key = ins.mnemonic
                self.unimpl[key] += 1
                text = f"{ins.mnemonic} {ins.op_str}".replace('"', "'")
                self.emit(f"{self.sync_out()} x86_unimpl(c, 0x{va:X}u, \"{text} ({e})\"); return;")
            nxt = va + ins.size
            prev_end = nxt
            # If the next instruction is not part of this function but control falls through,
            # jump/tail there explicitly.
            if not self.terminates(ins) and nxt not in f.insns:
                if nxt in self.starts:
                    self.emit(self.tail(nxt))
                else:
                    self.emit(f"{self.sync_out()} x86_unimpl(c, 0x{nxt:X}u, \"fell off decoded code\"); return;")
        self.out.append("}")
        return "\n".join(self.out)

    @staticmethod
    def terminates(ins):
        return ins.mnemonic in ("ret", "retf", "jmp", "hlt", "ud2", "int3", "iretd", "iret")

    def goto(self, t):
        if t in self.f.insns:
            return f"goto L_{t:08X};"
        return self.tail(t)

    # -- instructions --
    def insn(self, ins):
        m = ins.mnemonic
        ops = ins.operands
        va = ins.address
        nxt = va + ins.size
        prefix = ""
        if m.startswith(("rep ", "repe ", "repne ", "lock ")):
            prefix, m = m.split(" ", 1)
            if prefix == "lock":
                prefix = ""

        h = getattr(self, "i_" + m, None)
        if h is not None:
            return h(ins, ops, nxt) if not prefix else h(ins, ops, nxt, prefix)
        if m.startswith("j") and (m[1:] in COND or m[1:] in COND_ALIAS):
            t = ops[0].imm & 0xFFFFFFFF
            self.emit(f"if ({cond(m[1:])}) {{ {self.goto(t)} }}")
            return
        if m.startswith("set") and (m[3:] in COND or m[3:] in COND_ALIAS):
            self.emit(self.write(ins, ops[0], f"{cond(m[3:])} ? 1 : 0", 1))
            return
        if m.startswith("cmov") and (m[4:] in COND or m[4:] in COND_ALIAS):
            self.emit(f"if ({cond(m[4:])}) {{ {self.write(ins, ops[0], self.read(ins, ops[1]))} }}")
            return
        if m.startswith("f"):
            return self.x87(ins, m, ops)
        return self.simd(ins, m, ops)

    # ---- MMX / SSE ----
    MMX_BIN = {"paddb", "paddw", "paddd", "psubb", "psubw", "psubd", "paddsw", "psubsw", "paddusw", "pmullw",
               "pcmpeqb", "pcmpeqw", "pcmpgtb", "pcmpgtw", "pcmpgtd", "pavgb", "pand", "pandn", "por", "pxor",
               "pmaddwd", "packssdw", "packuswb", "punpcklbw", "punpckhbw", "punpcklwd", "punpckhwd",
               "punpckldq", "punpckhdq", "psllw", "pslld", "psllq", "psrlw", "psrld", "psrlq", "psraw", "psrad"}
    SSE_BIN = {"addps", "subps", "mulps", "divps", "minps", "maxps", "andps", "orps", "xorps", "andnps",
               "unpcklps", "unpckhps", "movlhps", "movhlps", "sqrtps", "rcpps", "rsqrtps"}

    def vreg(self, ins, op):
        n = ins.reg_name(op.reg)
        if n.startswith("mm"):
            return "mm", int(n[2:])
        if n.startswith("xmm"):
            return "xmm", int(n[3:])
        return "gpr", n

    def src64(self, ins, op):
        if op.type == X.X86_OP_IMM:
            return f"(uint64_t)0x{op.imm & 0xFF:X}u"
        if op.type == X.X86_OP_MEM:
            return f"RD64({self.addr(ins, op)})"
        kind, r = self.vreg(ins, op)
        if kind == "mm":
            return f"c->mm[{r}]"
        if kind == "xmm":
            return f"c->xmm[{r}].q[0]"
        raise Unsupported("mmx src")

    def src128(self, ins, op):
        if op.type == X.X86_OP_MEM:
            return f"({{ X128 t_; memcpy(&t_, g_mem + {self.addr(ins, op)}, 16); t_; }})"
        kind, r = self.vreg(ins, op)
        if kind != "xmm":
            raise Unsupported("sse src")
        return f"c->xmm[{r}]"

    def simd(self, ins, m, ops):
        e = self.emit
        if m in self.MMX_BIN:
            kind, d = self.vreg(ins, ops[0])
            if kind != "mm":
                raise Unsupported("sse2 integer")
            e(f"c->mm[{d}] = mmx_{m}(c->mm[{d}], {self.src64(ins, ops[1])});")
            return
        if m in self.SSE_BIN:
            kind, d = self.vreg(ins, ops[0])
            e(f"sse_{m}(&c->xmm[{d}], {self.src128(ins, ops[1])});")
            return
        if m == "shufps":
            kind, d = self.vreg(ins, ops[0])
            e(f"sse_shufps(&c->xmm[{d}], {self.src128(ins, ops[1])}, {ops[2].imm & 0xFF}u);")
            return
        if m == "movd":
            if ops[0].type == X.X86_OP_REG and self.vreg(ins, ops[0])[0] in ("mm", "xmm"):
                kind, d = self.vreg(ins, ops[0])
                v = self.read(ins, ops[1], 4)
                e(f"c->mm[{d}] = (uint32_t)({v});" if kind == "mm" else f"c->xmm[{d}] = (X128){{0}}; c->xmm[{d}].u[0] = {v};")
            else:
                kind, s = self.vreg(ins, ops[1])
                v = f"(uint32_t)c->mm[{s}]" if kind == "mm" else f"c->xmm[{s}].u[0]"
                e(self.write(ins, ops[0], v, 4))
            return
        if m == "movq":
            if ops[0].type == X.X86_OP_MEM:
                e(f"WR64({self.addr(ins, ops[0])}, {self.src64(ins, ops[1])});")
            else:
                kind, d = self.vreg(ins, ops[0])
                if kind == "mm":
                    e(f"c->mm[{d}] = {self.src64(ins, ops[1])};")
                else:
                    e(f"{{ uint64_t t_ = {self.src64(ins, ops[1])}; c->xmm[{d}].q[0] = t_; c->xmm[{d}].q[1] = 0; }}")
            return
        if m in ("movaps", "movups", "movntps"):
            if ops[0].type == X.X86_OP_MEM:
                kind, s = self.vreg(ins, ops[1])
                e(f"WR128({self.addr(ins, ops[0])}, &c->xmm[{s}]);")
            else:
                kind, d = self.vreg(ins, ops[0])
                e(f"c->xmm[{d}] = {self.src128(ins, ops[1])};")
            return
        if m == "movss":
            if ops[0].type == X.X86_OP_MEM:
                kind, s = self.vreg(ins, ops[1])
                e(f"WR32({self.addr(ins, ops[0])}, c->xmm[{s}].u[0]);")
            else:
                kind, d = self.vreg(ins, ops[0])
                if ops[1].type == X.X86_OP_MEM:
                    e(f"c->xmm[{d}] = (X128){{0}}; c->xmm[{d}].u[0] = RD32({self.addr(ins, ops[1])});")
                else:
                    e(f"c->xmm[{d}].u[0] = c->xmm[{self.vreg(ins, ops[1])[1]}].u[0];")
            return
        if m in ("movlps", "movhps"):
            lane = 0 if m == "movlps" else 1
            if ops[0].type == X.X86_OP_MEM:
                e(f"WR64({self.addr(ins, ops[0])}, c->xmm[{self.vreg(ins, ops[1])[1]}].q[{lane}]);")
            else:
                e(f"c->xmm[{self.vreg(ins, ops[0])[1]}].q[{lane}] = RD64({self.addr(ins, ops[1])});")
            return
        if m in ("cvttss2si", "cvtss2si"):
            src = f"RDF32({self.addr(ins, ops[1])})" if ops[1].type == X.X86_OP_MEM else \
                f"c->xmm[{self.vreg(ins, ops[1])[1]}].f[0]"
            fn = "x86_cvtf2i_trunc" if m == "cvttss2si" else "x86_cvtf2i_near"   # x86 result out of range (ARM saturates)
            e(self.write(ins, ops[0], f"{fn}({src})", 4))
            return
        if m in ("cvtps2pi", "cvttps2pi"):
            # two packed floats (xmm low qword or m64) -> two int32 in an MMX register
            kind, d = self.vreg(ins, ops[0])
            src = self.src64(ins, ops[1])
            fn = "x86_cvtf2i_trunc" if m == "cvttps2pi" else "x86_cvtf2i_near"
            e(f"{{ uint64_t t_ = {src}; float a_, b_; uint32_t lo_ = (uint32_t)t_, hi_ = (uint32_t)(t_ >> 32); "
              f"memcpy(&a_, &lo_, 4); memcpy(&b_, &hi_, 4); "
              f"c->mm[{d}] = (uint64_t){fn}(a_) | ((uint64_t){fn}(b_) << 32); }}")
            return
        if m == "cvtpi2ps":
            kind, d = self.vreg(ins, ops[0])
            e(f"{{ uint64_t t_ = {self.src64(ins, ops[1])}; c->xmm[{d}].f[0] = (float)(int32_t)t_; "
              f"c->xmm[{d}].f[1] = (float)(int32_t)(t_ >> 32); }}")
            return
        if m == "pshufw":
            kind, d = self.vreg(ins, ops[0])
            imm = ops[2].imm & 0xFF
            e(f"{{ uint64_t t_ = {self.src64(ins, ops[1])}; c->mm[{d}] = "
              + " | ".join(f"(((t_ >> {16 * ((imm >> (2 * i)) & 3)}) & 0xFFFFull) << {16 * i})" for i in range(4))
              + "; }")
            return
        if m == "xlatb":
            e("eax = (eax & 0xFFFFFF00u) | RD8(ebx + (uint8_t)eax);")
            return
        if m in ("wbinvd", "invd"):
            return
        raise Unsupported("mnemonic")

    # data movement
    def i_mov(self, ins, ops, nxt):
        if ops[0].type == X.X86_OP_REG and ins.reg_name(ops[0].reg) in ("ds", "es", "fs", "gs", "ss", "cs"):
            raise Unsupported("segment load")
        if ops[1].type == X.X86_OP_REG and ins.reg_name(ops[1].reg) in ("ds", "es", "fs", "gs", "ss", "cs"):
            raise Unsupported("segment read")
        self.emit(self.write(ins, ops[0], self.read(ins, ops[1], ops[0].size)))

    def i_movzx(self, ins, ops, nxt):
        self.emit(self.write(ins, ops[0], self.read(ins, ops[1])))

    def i_movsx(self, ins, ops, nxt):
        s = ops[1].size
        self.emit(self.write(ins, ops[0], f"({STYPE[ops[0].size]})({STYPE[s]}){self.read(ins, ops[1])}"))

    def i_lea(self, ins, ops, nxt):
        self.emit(self.write(ins, ops[0], self.addr(ins, ops[1])))

    def i_xchg(self, ins, ops, nxt):
        s = ops[0].size
        self.emit(f"{{ {CTYPE[s]} t0 = {self.read(ins, ops[0])}, t1 = {self.read(ins, ops[1])}; "
                  f"{self.write(ins, ops[0], 't1')} {self.write(ins, ops[1], 't0')} }}")

    def i_push(self, ins, ops, nxt):
        s = ops[0].size if ops[0].type != X.X86_OP_IMM else 4
        if ops[0].type == X.X86_OP_REG and ins.reg_name(ops[0].reg) in ("ds", "es", "fs", "gs", "ss", "cs"):
            self.emit("esp -= 4; WR32(esp, 0);")
            return
        v = self.read(ins, ops[0], s)
        if ops[0].type == X.X86_OP_IMM:
            v = f"(uint32_t)0x{ops[0].imm & 0xFFFFFFFF:X}u"
        self.emit(f"{{ uint32_t t = {v}; esp -= {s}; WR{s * 8}(esp, ({CTYPE[s]})t); }}")

    def i_pop(self, ins, ops, nxt):
        s = ops[0].size
        if ops[0].type == X.X86_OP_REG and ins.reg_name(ops[0].reg) in ("ds", "es", "fs", "gs", "ss", "cs"):
            self.emit("esp += 4;")
            return
        # pop [esp+x] uses esp after the increment
        self.emit(f"{{ {CTYPE[s]} t = RD{s * 8}(esp); esp += {s}; {self.write(ins, ops[0], 't')} }}")

    def i_pushal(self, ins, ops, nxt):
        self.emit("{ uint32_t t = esp; esp -= 4; WR32(esp, eax); esp -= 4; WR32(esp, ecx); esp -= 4; WR32(esp, edx); "
                  "esp -= 4; WR32(esp, ebx); esp -= 4; WR32(esp, t); esp -= 4; WR32(esp, ebp); esp -= 4; WR32(esp, esi); "
                  "esp -= 4; WR32(esp, edi); }")

    def i_popal(self, ins, ops, nxt):
        self.emit("edi = RD32(esp); esi = RD32(esp+4); ebp = RD32(esp+8); ebx = RD32(esp+16); edx = RD32(esp+20); "
                  "ecx = RD32(esp+24); eax = RD32(esp+28); esp += 32;")

    def i_pushfd(self, ins, ops, nxt):
        self.emit("esp -= 4; WR32(esp, 0x202u | cf | (pf<<2) | (zf<<6) | (sf<<7) | (c->df<<10) | (of<<11));")

    def i_popfd(self, ins, ops, nxt):
        self.emit("{ uint32_t t = RD32(esp); esp += 4; cf = t & 1; pf = (t>>2)&1; zf = (t>>6)&1; sf = (t>>7)&1; "
                  "c->df = (t>>10)&1; of = (t>>11)&1; }")

    def i_lahf(self, ins, ops, nxt):
        self.emit("eax = (eax & 0xFFFF00FFu) | ((uint32_t)(0x02 | cf | (pf<<2) | (zf<<6) | (sf<<7)) << 8);")

    def i_sahf(self, ins, ops, nxt):
        self.emit("{ uint32_t t = eax >> 8; cf = t & 1; pf = (t>>2)&1; zf = (t>>6)&1; sf = (t>>7)&1; }")

    def i_cdq(self, ins, ops, nxt):
        self.emit("edx = (uint32_t)((int32_t)eax >> 31);")

    def i_cwde(self, ins, ops, nxt):
        self.emit("eax = (uint32_t)(int32_t)(int16_t)eax;")

    def i_cwd(self, ins, ops, nxt):
        self.emit("edx = (edx & 0xFFFF0000u) | (uint16_t)((int16_t)eax >> 15);")

    def i_cbw(self, ins, ops, nxt):
        self.emit("eax = (eax & 0xFFFF0000u) | (uint16_t)(int16_t)(int8_t)eax;")

    def i_bswap(self, ins, ops, nxt):
        r = ins.reg_name(ops[0].reg)
        self.emit(f"{r} = __builtin_bswap32({r});")

    def i_nop(self, ins, ops, nxt):
        pass

    i_wait = i_nop
    i_prefetch = i_nop
    i_prefetchnta = i_nop
    i_prefetcht0 = i_nop
    i_sfence = i_nop
    i_emms = i_nop
    i_femms = i_nop

    def i_clc(self, ins, ops, nxt):
        self.emit("cf = 0;")

    def i_stc(self, ins, ops, nxt):
        self.emit("cf = 1;")

    def i_cmc(self, ins, ops, nxt):
        self.emit("cf = !cf;")

    def i_cld(self, ins, ops, nxt):
        self.emit("c->df = 0;")

    def i_std(self, ins, ops, nxt):
        self.emit("c->df = 1;")

    def i_cli(self, ins, ops, nxt):
        pass

    i_sti = i_cli

    # arithmetic
    def arith(self, ins, ops, kind, carry_in=None):
        s = ops[0].size
        t, st = CTYPE[s], STYPE[s]
        a = self.read(ins, ops[0])
        b = self.read(ins, ops[1], s)
        w = kind not in ("cmp",)
        sub = kind in ("sub", "cmp", "sbb")
        cin = "cf" if carry_in else "0"
        code = [f"{{ {t} a = {a}, b = {b}, ci = {cin};"]
        if sub:
            code.append(f"{t} r = ({t})(a - b - ci); cf = ci ? (a <= b) : (a < b); of = ((a ^ b) & (a ^ r)) >> {BITS[s]};")
        else:
            code.append(f"{t} r = ({t})(a + b + ci); cf = ci ? (r <= a) : (r < a); of = (~(a ^ b) & (a ^ r)) >> {BITS[s]};")
        code.append(self.flags_szp("r", s))
        if w:
            code.append(self.write(ins, ops[0], "r"))
        code.append("}")
        self.emit(" ".join(code))

    def i_add(self, ins, ops, nxt):
        self.arith(ins, ops, "add")

    def i_adc(self, ins, ops, nxt):
        self.arith(ins, ops, "add", True)

    def i_sub(self, ins, ops, nxt):
        if ops[0].type == X.X86_OP_REG and ops[1].type == X.X86_OP_REG and ops[0].reg == ops[1].reg:
            self.emit(self.write(ins, ops[0], "0") + " cf = 0; of = 0; zf = 1; sf = 0; pf = 1;")
            return
        self.arith(ins, ops, "sub")

    def i_sbb(self, ins, ops, nxt):
        self.arith(ins, ops, "sbb", True)

    def i_cmp(self, ins, ops, nxt):
        self.arith(ins, ops, "cmp")

    def logic(self, ins, ops, op, write=True):
        s = ops[0].size
        t = CTYPE[s]
        if op == "^" and ops[1].type == X.X86_OP_REG and ops[0].type == X.X86_OP_REG and ops[0].reg == ops[1].reg:
            self.emit(self.write(ins, ops[0], "0") + " cf = 0; of = 0; zf = 1; sf = 0; pf = 1;")
            return
        code = f"{{ {t} r = ({t})({self.read(ins, ops[0])} {op} {self.read(ins, ops[1], s)}); {self.flags_logic('r', s)}"
        if write:
            code += " " + self.write(ins, ops[0], "r")
        self.emit(code + " }")

    def i_and(self, ins, ops, nxt):
        self.logic(ins, ops, "&")

    def i_or(self, ins, ops, nxt):
        self.logic(ins, ops, "|")

    def i_xor(self, ins, ops, nxt):
        self.logic(ins, ops, "^")

    def i_test(self, ins, ops, nxt):
        self.logic(ins, ops, "&", write=False)

    def i_not(self, ins, ops, nxt):
        s = ops[0].size
        self.emit(self.write(ins, ops[0], f"~{self.read(ins, ops[0])}"))

    def i_neg(self, ins, ops, nxt):
        s = ops[0].size
        t = CTYPE[s]
        self.emit(f"{{ {t} a = {self.read(ins, ops[0])}, r = ({t})(0 - a); cf = a != 0; "
                  f"of = (a & r) >> {BITS[s]}; {self.flags_szp('r', s)} {self.write(ins, ops[0], 'r')} }}")

    def incdec(self, ins, ops, d):
        s = ops[0].size
        t = CTYPE[s]
        lim = (1 << BITS[s]) if d > 0 else (1 << BITS[s])
        ofc = f"r == 0x{lim:X}u" if d > 0 else f"a == 0x{lim:X}u"
        self.emit(f"{{ {t} a = {self.read(ins, ops[0])}, r = ({t})(a {'+' if d > 0 else '-'} 1); of = {ofc}; "
                  f"{self.flags_szp('r', s)} {self.write(ins, ops[0], 'r')} }}")

    def i_inc(self, ins, ops, nxt):
        self.incdec(ins, ops, 1)

    def i_dec(self, ins, ops, nxt):
        self.incdec(ins, ops, -1)

    def i_imul(self, ins, ops, nxt):
        if len(ops) == 1:
            s = ops[0].size
            if s == 4:
                self.emit(f"{{ int64_t r = (int64_t)(int32_t)eax * (int32_t){self.read(ins, ops[0])}; eax = (uint32_t)r; "
                          f"edx = (uint32_t)(r >> 32); cf = of = (r != (int32_t)r); }}")
            elif s == 2:
                self.emit(f"{{ int32_t r = (int32_t)(int16_t)eax * (int16_t){self.read(ins, ops[0])}; "
                          f"eax = (eax & 0xFFFF0000u) | (uint16_t)r; edx = (edx & 0xFFFF0000u) | (uint16_t)(r >> 16); "
                          f"cf = of = (r != (int16_t)r); }}")
            else:
                self.emit(f"{{ int16_t r = (int16_t)((int8_t)eax * (int8_t){self.read(ins, ops[0])}); "
                          f"eax = (eax & 0xFFFF0000u) | (uint16_t)r; cf = of = (r != (int8_t)r); }}")
            return
        s = ops[0].size
        a = self.read(ins, ops[1] if len(ops) == 3 else ops[0])
        b = self.read(ins, ops[2] if len(ops) == 3 else ops[1], s)
        st = STYPE[s]
        self.emit(f"{{ int64_t r = (int64_t)({st}){a} * ({st}){b}; cf = of = (r != ({st})r); "
                  f"{self.write(ins, ops[0], 'r')} }}")

    def i_mul(self, ins, ops, nxt):
        s = ops[0].size
        if s == 4:
            self.emit(f"{{ uint64_t r = (uint64_t)eax * {self.read(ins, ops[0])}; eax = (uint32_t)r; edx = (uint32_t)(r >> 32); "
                      f"cf = of = edx != 0; }}")
        elif s == 2:
            self.emit(f"{{ uint32_t r = (uint32_t)(uint16_t)eax * {self.read(ins, ops[0])}; eax = (eax & 0xFFFF0000u) | (uint16_t)r; "
                      f"edx = (edx & 0xFFFF0000u) | (uint16_t)(r >> 16); cf = of = (r >> 16) != 0; }}")
        else:
            self.emit(f"{{ uint16_t r = (uint16_t)((uint8_t)eax * {self.read(ins, ops[0])}); eax = (eax & 0xFFFF0000u) | r; "
                      f"cf = of = (r >> 8) != 0; }}")

    def i_div(self, ins, ops, nxt, signed=False):
        s = ops[0].size
        d = self.read(ins, ops[0])
        if s == 4:
            if signed:
                self.emit(f"{{ int64_t n = (int64_t)(((uint64_t)edx << 32) | eax); int32_t dv = (int32_t){d}; "
                          f"eax = (uint32_t)(int32_t)(n / dv); edx = (uint32_t)(int32_t)(n % dv); }}")
            else:
                self.emit(f"{{ uint64_t n = ((uint64_t)edx << 32) | eax; uint32_t dv = {d}; "
                          f"eax = (uint32_t)(n / dv); edx = (uint32_t)(n % dv); }}")
        elif s == 2:
            ty = "int32_t" if signed else "uint32_t"
            dt = "int16_t" if signed else "uint16_t"
            self.emit(f"{{ {ty} n = ({ty})(((edx & 0xFFFF) << 16) | (eax & 0xFFFF)); {dt} dv = ({dt}){d}; "
                      f"eax = (eax & 0xFFFF0000u) | (uint16_t)(n / dv); edx = (edx & 0xFFFF0000u) | (uint16_t)(n % dv); }}")
        else:
            ty = "int16_t" if signed else "uint16_t"
            dt = "int8_t" if signed else "uint8_t"
            self.emit(f"{{ {ty} n = ({ty})(uint16_t)eax; {dt} dv = ({dt}){d}; "
                      f"eax = (eax & 0xFFFF0000u) | (uint8_t)(n / dv) | ((uint32_t)(uint8_t)(n % dv) << 8); }}")

    def i_idiv(self, ins, ops, nxt):
        self.i_div(ins, ops, nxt, signed=True)

    def shift(self, ins, ops, kind):
        s = ops[0].size
        t, st = CTYPE[s], STYPE[s]
        cnt = "1" if len(ops) == 1 else self.read(ins, ops[1], 1)
        bits = s * 8
        a = self.read(ins, ops[0])
        if kind == "shl":
            body = (f"r = ({t})((uint32_t)a << n); cf = n <= {bits} ? ((uint32_t)a >> ({bits} - n)) & 1 : 0; "
                    f"of = (r >> {BITS[s]}) ^ cf;")
        elif kind == "shr":
            body = f"r = ({t})((uint32_t)a >> n); cf = ((uint32_t)a >> (n - 1)) & 1; of = (a >> {BITS[s]}) & 1;"
        elif kind == "sar":
            body = f"r = ({t})(({st})a >> (n > {bits - 1} ? {bits - 1} : n)); cf = (({st})a >> (n > {bits} ? {bits - 1} : n - 1)) & 1; of = 0;"
        elif kind == "rol":
            body = f"unsigned k = n % {bits}; r = ({t})((a << k) | (a >> (({bits} - k) % {bits}))); cf = r & 1; of = (r >> {BITS[s]}) ^ cf;"
        elif kind == "ror":
            body = f"unsigned k = n % {bits}; r = ({t})((a >> k) | (a << (({bits} - k) % {bits}))); cf = (r >> {BITS[s]}) & 1; of = ((r >> {BITS[s]}) ^ (r >> {BITS[s] - 1})) & 1;"
        elif kind in ("rcl", "rcr"):
            loop = ("for (unsigned i = 0; i < n; i++) { uint8_t hi = (r >> %d) & 1; r = (%s)((r << 1) | cf); cf = hi; }"
                    % (BITS[s], t)) if kind == "rcl" else \
                   ("for (unsigned i = 0; i < n; i++) { uint8_t lo = r & 1; r = (%s)((r >> 1) | ((%s)cf << %d)); cf = lo; }"
                    % (t, t, BITS[s]))
            body = f"r = a; {loop} of = 0;"
        else:
            raise Unsupported(kind)
        flags = "" if kind in ("rol", "ror", "rcl", "rcr") else self.flags_szp("r", s)
        self.emit(f"{{ {t} a = {a}, r; unsigned n = ({cnt}) & 31; if (n) {{ {body} {flags} "
                  f"{self.write(ins, ops[0], 'r')} }} }}")

    def i_shl(self, ins, ops, nxt):
        self.shift(ins, ops, "shl")

    i_sal = i_shl

    def i_shr(self, ins, ops, nxt):
        self.shift(ins, ops, "shr")

    def i_sar(self, ins, ops, nxt):
        self.shift(ins, ops, "sar")

    def i_rol(self, ins, ops, nxt):
        self.shift(ins, ops, "rol")

    def i_ror(self, ins, ops, nxt):
        self.shift(ins, ops, "ror")

    def i_rcl(self, ins, ops, nxt):
        self.shift(ins, ops, "rcl")

    def i_rcr(self, ins, ops, nxt):
        self.shift(ins, ops, "rcr")

    def i_shld(self, ins, ops, nxt, right=False):
        if ops[0].size != 4:
            raise Unsupported("16-bit shld")
        a, b = self.read(ins, ops[0]), self.read(ins, ops[1])
        n = self.read(ins, ops[2], 1)
        if right:
            body = "r = (a >> n) | (b << (32 - n)); cf = (a >> (n - 1)) & 1;"
        else:
            body = "r = (a << n) | (b >> (32 - n)); cf = (a >> (32 - n)) & 1;"
        self.emit(f"{{ uint32_t a = {a}, b = {b}, r; unsigned n = ({n}) & 31; if (n) {{ {body} of = 0; "
                  f"{self.flags_szp('r', 4)} {self.write(ins, ops[0], 'r')} }} }}")

    def i_shrd(self, ins, ops, nxt):
        self.i_shld(ins, ops, nxt, right=True)

    def i_bsf(self, ins, ops, nxt):
        self.emit(f"{{ uint32_t v = {self.read(ins, ops[1])}; zf = v == 0; if (v) {{ {self.write(ins, ops[0], '__builtin_ctz(v)')} }} }}")

    def i_bsr(self, ins, ops, nxt):
        self.emit(f"{{ uint32_t v = {self.read(ins, ops[1])}; zf = v == 0; if (v) {{ {self.write(ins, ops[0], '31 - __builtin_clz(v)')} }} }}")

    def i_bt(self, ins, ops, nxt):
        self.emit(f"cf = ({self.read(ins, ops[0])} >> ({self.read(ins, ops[1])} & {ops[0].size * 8 - 1})) & 1;")

    def i_xadd(self, ins, ops, nxt):
        s = ops[0].size
        t = CTYPE[s]
        self.emit(f"{{ {t} a = {self.read(ins, ops[0])}, b = {self.read(ins, ops[1])}, r = ({t})(a + b); cf = r < a; "
                  f"of = (~(a ^ b) & (a ^ r)) >> {BITS[s]}; {self.flags_szp('r', s)} {self.write(ins, ops[1], 'a')} "
                  f"{self.write(ins, ops[0], 'r')} }}")

    def i_cmpxchg(self, ins, ops, nxt):
        s = ops[0].size
        t = CTYPE[s]
        acc = {1: "al", 2: "ax", 4: "eax"}[s]
        self.emit(f"{{ {t} d = {self.read(ins, ops[0])}, a = {self.reg_read(acc)}; zf = d == a; "
                  f"if (zf) {{ {self.write(ins, ops[0], self.read(ins, ops[1]))} }} else {{ {self.reg_write(acc, 'd')} }} }}")

    # control flow
    def i_jmp(self, ins, ops, nxt):
        op = ops[0]
        if op.type == X.X86_OP_IMM:
            self.emit(self.goto(op.imm & 0xFFFFFFFF))
            return
        targets = self.f.tables.get(ins.address)
        idx_expr = None
        if targets:
            idx_expr = self.reg_read(ins.reg_name(op.mem.index))
            cases = " ".join(f"case {i}: goto L_{t:08X};" for i, t in enumerate(targets) if t is not None)
            self.emit(f"switch ({idx_expr}) {{ {cases} default: break; }}")
        self.emit(f"{{ uint32_t t = {self.read(ins, op, 4)}; {self.sync_out()} x86_call_indirect(c, t); return; }}")

    def i_call(self, ins, ops, nxt):
        op = ops[0]
        if op.type == X.X86_OP_IMM:
            t = op.imm & 0xFFFFFFFF
            if t == nxt:  # call $+5 / pop reg  (get EIP)
                self.emit(f"esp -= 4; WR32(esp, 0x{nxt:X}u);")
                return
            self.emit(self.call_target(t, nxt))
            return
        self.emit(f"{{ uint32_t t = {self.read(ins, op, 4)}; esp -= 4; WR32(esp, 0x{nxt:X}u); {self.sync_out()} "
                  f"x86_call_indirect(c, t); {self.sync_in()} }}")

    def i_ret(self, ins, ops, nxt):
        n = ops[0].imm if ops else 0
        self.emit(f"esp += {4 + n}; {self.sync_out()} return;")

    def i_leave(self, ins, ops, nxt):
        self.emit("esp = ebp; ebp = RD32(esp); esp += 4;")

    def i_enter(self, ins, ops, nxt):
        size, level = ops[0].imm, ops[1].imm
        if level:
            raise Unsupported("enter level")
        self.emit(f"esp -= 4; WR32(esp, ebp); ebp = esp; esp -= {size};")

    def loopish(self, ins, ops, condexpr):
        t = ops[0].imm & 0xFFFFFFFF
        self.emit(f"ecx -= 1; if (ecx != 0{condexpr}) {{ {self.goto(t)} }}")

    def i_loop(self, ins, ops, nxt):
        self.loopish(ins, ops, "")

    def i_loope(self, ins, ops, nxt):
        self.loopish(ins, ops, " && zf")

    def i_loopne(self, ins, ops, nxt):
        self.loopish(ins, ops, " && !zf")

    def i_jecxz(self, ins, ops, nxt):
        self.emit(f"if (ecx == 0) {{ {self.goto(ops[0].imm & 0xFFFFFFFF)} }}")

    def i_int3(self, ins, ops, nxt):
        self.emit(f"{self.sync_out()} x86_int(c, 0x{ins.address:X}u, 3); return;")

    def i_int(self, ins, ops, nxt):
        self.emit(f"{self.sync_out()} x86_int(c, 0x{ins.address:X}u, {ops[0].imm}); {self.sync_in()}")

    def i_hlt(self, ins, ops, nxt):
        self.emit(f"{self.sync_out()} x86_unimpl(c, 0x{ins.address:X}u, \"hlt\"); return;")

    i_ud2 = i_hlt

    def i_rdtsc(self, ins, ops, nxt):
        self.emit("{ uint64_t t = x86_rdtsc(c); eax = (uint32_t)t; edx = (uint32_t)(t >> 32); }")

    def i_in(self, ins, ops, nxt):
        s = ops[0].size
        port = self.read(ins, ops[1], 2) if ops[1].type == X.X86_OP_REG else f"0x{ops[1].imm:X}u"
        self.emit(self.write(ins, ops[0], f"x86_in(c, {port}, {s})"))

    def i_out(self, ins, ops, nxt):
        s = ops[1].size
        port = self.read(ins, ops[0], 2) if ops[0].type == X.X86_OP_REG else f"0x{ops[0].imm:X}u"
        self.emit(f"x86_out(c, {port}, {self.read(ins, ops[1])}, {s});")

    # string ops
    def string(self, ins, kind, size, prefix=""):
        t = CTYPE[size]
        step = f"(c->df ? -{size} : {size})"
        if kind == "movs":
            body = f"WR{size*8}(edi, RD{size*8}(esi)); esi += {step}; edi += {step};"
        elif kind == "stos":
            body = f"WR{size*8}(edi, ({t})eax); edi += {step};"
        elif kind == "lods":
            body = self.reg_write({1: "al", 2: "ax", 4: "eax"}[size], f"RD{size*8}(esi)") + f" esi += {step};"
        elif kind in ("cmps", "scas"):
            a = f"RD{size*8}(esi)" if kind == "cmps" else f"({t})eax"
            b = f"RD{size*8}(edi)"
            adv = f"esi += {step}; edi += {step};" if kind == "cmps" else f"edi += {step};"
            body = (f"{{ {t} a = {a}, b = {b}, r = ({t})(a - b); cf = a < b; of = ((a ^ b) & (a ^ r)) >> {BITS[size]}; "
                    f"{self.flags_szp('r', size)} {adv} }}")
        else:
            raise Unsupported(kind)
        if not prefix:
            self.emit(body)
        elif kind in ("cmps", "scas"):
            stop = "!zf" if prefix in ("repe", "rep") else "zf"
            self.emit(f"while (ecx) {{ {body} ecx--; if ({stop}) break; }}")
        elif kind == "movs" and size == 4:
            self.emit("if (!c->df && ecx && (edi <= esi || edi >= esi + ecx * 4)) { GMOVE(edi, esi, (size_t)ecx * 4); esi += ecx * 4; edi += ecx * 4; ecx = 0; }")
            self.emit(f"while (ecx) {{ {body} ecx--; }}")
        else:
            self.emit(f"while (ecx) {{ {body} ecx--; }}")

    def _str(kind, size):
        def h(self, ins, ops, nxt, prefix=""):
            self.string(ins, kind, size, prefix)
        return h

    i_movsb, i_movsw, i_movsd = _str("movs", 1), _str("movs", 2), _str("movs", 4)
    i_stosb, i_stosw, i_stosd = _str("stos", 1), _str("stos", 2), _str("stos", 4)
    i_lodsb, i_lodsw, i_lodsd = _str("lods", 1), _str("lods", 2), _str("lods", 4)
    i_cmpsb, i_cmpsw, i_cmpsd = _str("cmps", 1), _str("cmps", 2), _str("cmps", 4)
    i_scasb, i_scasw, i_scasd = _str("scas", 1), _str("scas", 2), _str("scas", 4)

    # ---- x87 ----
    def fsrc(self, ins, op):
        """Value of a memory or st(i) operand as double."""
        if op.type == X.X86_OP_REG:
            return f"ST({self.sti(ins, op)})"
        a = self.addr(ins, op)
        return {4: f"(double)RDF32({a})", 8: f"RDF64({a})", 10: f"x87_load80({a})"}[op.size]

    def sti(self, ins, op):
        name = ins.reg_name(op.reg)
        if not name.startswith("st"):
            raise Unsupported("x87 reg")
        return int(name[3]) if "(" in name else 0

    def fstore(self, ins, op, v):
        if op.type == X.X86_OP_REG:
            return f"ST({self.sti(ins, op)}) = {v};"
        a = self.addr(ins, op)
        return {4: f"WRF32({a}, (float)({v}));", 8: f"WRF64({a}, {v});", 10: f"x87_store80({a}, {v});"}[op.size]

    def iread(self, ins, op):
        a = self.addr(ins, op)
        return {2: f"(double)(int16_t)RD16({a})", 4: f"(double)(int32_t)RD32({a})", 8: f"(double)(int64_t)RD64({a})"}[op.size]

    def x87(self, ins, m, ops):
        e = self.emit
        n = len(ops)
        arith = {"add": "+", "sub": "-", "subr": "-r", "mul": "*", "div": "/", "divr": "/r"}
        if m in ("fld",):
            e(f"{{ double v = {self.fsrc(ins, ops[0])}; FPUSH(c, v); }}")
        elif m == "fild":
            e(f"FPUSH(c, {self.iread(ins, ops[0])});")
        elif m in ("fst", "fstp"):
            e(self.fstore(ins, ops[0], "ST(0)") + (" FPOP(c);" if m == "fstp" else ""))
        elif m in ("fist", "fistp", "fisttp"):
            sz = ops[0].size
            a = self.addr(ins, ops[0])
            if m == "fisttp":
                conv = {2: f"WR16({a}, (uint16_t)FISTT16(ST(0)));", 4: f"WR32({a}, (uint32_t)FISTT32(ST(0)));",
                        8: f"WR64({a}, (uint64_t)FISTT64(ST(0)));"}[sz]
            else:
                conv = {2: f"WR16({a}, (uint16_t)FIST16(c, ST(0)));", 4: f"WR32({a}, (uint32_t)FIST32(c, ST(0)));",
                        8: f"WR64({a}, (uint64_t)FIST64(c, ST(0)));"}[sz]
            e(conv + (" FPOP(c);" if m != "fist" else ""))
        elif m == "fxch":
            i = max((self.sti(ins, o) for o in ops), default=1) or 1
            e(f"{{ double t = ST(0); ST(0) = ST({i}); ST({i}) = t; }}")
        elif m in ("fldz", "fld1", "fldpi", "fldl2e", "fldln2", "fldlg2", "fldl2t"):
            k = {"fldz": "0.0", "fld1": "1.0", "fldpi": "3.14159265358979323846", "fldl2e": "1.44269504088896340736",
                 "fldln2": "0.693147180559945309417", "fldlg2": "0.301029995663981195214",
                 "fldl2t": "3.32192809488736234787"}[m]
            e(f"FPUSH(c, {k});")
        elif m in ("fadd", "fsub", "fsubr", "fmul", "fdiv", "fdivr",
                   "faddp", "fsubp", "fsubrp", "fmulp", "fdivp", "fdivrp"):
            pop = m.endswith("p")
            base = m[1:-1] if pop else m[1:]
            op = arith[base]
            rev = op.endswith("r")
            op = op[0]
            if n == 0:
                d, s_ = "ST(1)", "ST(0)"
                pop = True
            elif n == 1 and pop:
                d, s_ = f"ST({self.sti(ins, ops[0])})", "ST(0)"
            elif n == 1:
                d, s_ = "ST(0)", self.fsrc(ins, ops[0])
            else:
                d, s_ = f"ST({self.sti(ins, ops[0])})", f"ST({self.sti(ins, ops[1])})"
            expr = f"({s_}) {op} ({d})" if rev else f"({d}) {op} ({s_})"
            e(f"{d} = {expr};" + (" FPOP(c);" if pop else ""))
        elif m in ("fiadd", "fisub", "fisubr", "fimul", "fidiv", "fidivr"):
            op = arith[m[2:]]
            rev = op.endswith("r")
            op = op[0]
            v = self.iread(ins, ops[0])
            e(f"ST(0) = {v} {op} ST(0);" if rev else f"ST(0) = ST(0) {op} {v};")
        elif m in ("fcom", "fcomp", "fucom", "fucomp", "fcompp", "fucompp", "ficom", "ficomp", "ftst"):
            if m == "ftst":
                src = "0.0"
            elif m.startswith("fi"):
                src = self.iread(ins, ops[0])
            elif n:
                src = self.fsrc(ins, ops[0])
            else:
                src = "ST(1)"
            pops = 2 if m.endswith("pp") else 1 if m.endswith("p") else 0
            e(f"FCOM(c, ST(0), {src});" + " FPOP(c);" * pops)
        elif m in ("fcomi", "fcomip", "fucomi", "fucomip", "fcompi", "fucompi"):
            i = self.sti(ins, ops[1]) if n == 2 else self.sti(ins, ops[0]) if n else 1
            e(f"FCOMI(ST(0), ST({i}));" + (" FPOP(c);" if "p" in m[4:] else ""))
        elif m in ("fnstsw", "fstsw"):
            e(self.write(ins, ops[0], "FSTSW(c)", 2))
        elif m in ("fnstcw", "fstcw"):
            e(self.write(ins, ops[0], "c->fcw", 2))
        elif m == "fldcw":
            e(f"c->fcw = {self.read(ins, ops[0], 2)};")
        # transcendental functions: gt_* (runtime detmath.c, musl) give the same bits with every host C library
        elif m in ("fchs", "fabs", "fsqrt", "fsin", "fcos", "frndint"):
            f = {"fchs": "-ST(0)", "fabs": "fabs(ST(0))", "fsqrt": "sqrt(ST(0))", "fsin": "gt_sin(ST(0))",
                 "fcos": "gt_cos(ST(0))", "frndint": "FROUND(c, ST(0))"}[m]
            e(f"ST(0) = {f};")
        elif m == "fsincos":
            e("{ double v = ST(0); ST(0) = gt_sin(v); FPUSH(c, gt_cos(v)); }")
        elif m == "fptan":
            e("ST(0) = gt_tan(ST(0)); FPUSH(c, 1.0);")
        elif m == "fpatan":
            e("ST(1) = gt_atan2(ST(1), ST(0)); FPOP(c);")
        elif m == "fyl2x":
            e("ST(1) = ST(1) * gt_log2(ST(0)); FPOP(c);")
        elif m == "f2xm1":
            e("ST(0) = gt_exp2(ST(0)) - 1.0;")
        elif m == "fscale":
            e("ST(0) = ldexp(ST(0), (int)trunc(ST(1)));")
        elif m in ("fprem", "fprem1"):
            fn = "fmod" if m == "fprem" else "remainder"
            e(f"ST(0) = {fn}(ST(0), ST(1)); c->fsw &= ~0x0400;")
        elif m == "fxam":
            e("{ double v = ST(0); uint16_t s = c->fsw & ~0x4700; if (signbit(v)) s |= 0x0200; "
              "if (isnan(v)) s |= 0x0100; else if (isinf(v)) s |= 0x0500; else if (v == 0) s |= 0x4000; else s |= 0x0400; c->fsw = s; }")
        elif m in ("ffree", "ffreep"):
            if m == "ffreep":
                e("FPOP(c);")
        elif m in ("fnclex", "fclex", "fninit", "finit"):
            if "init" in m:
                e("c->top = 0; c->fcw = 0x037F; c->fsw = 0;")
            else:
                e("c->fsw &= 0x7F00;")
        elif m.startswith("fcmov"):
            cc = {"fcmovb": "cf", "fcmove": "zf", "fcmovbe": "(cf|zf)", "fcmovu": "pf", "fcmovnb": "!cf",
                  "fcmovne": "!zf", "fcmovnbe": "(!cf&&!zf)", "fcmovnu": "!pf"}[m]
            e(f"if ({cc}) ST(0) = ST({self.sti(ins, ops[1])});")
        else:
            raise Unsupported("x87")


# --------------------------------------------------------------------------- driver

# Host-side tunables patched into specific lifted functions: (va, old C text, new C text, expected count).
# 95FB0 (frame end) busy-waits until GetTickCount - last >= 34 ms (the 29.4 fps cap); gt_frame_need() (runtime main.c)
# returns the ms from the last frame to the next boundary of the game's 60 Hz tick clock instead (2 ticks = 30.0 fps,
# 1 tick = 60.0 fps: exactly one or two ticks per frame, so dt never jitters). Before: g_frame_ms (runtime main.c,
# GT_FPS=60 -> 17 ms) replaces the constant. The game's time step comes from the elapsed 60 Hz vsync count.
# 7A9E0 (ProcessSkinFX: hit flash, death dissolve, spawn effects) advances its animation by [BEB238] >> 1, the
# elapsed 60 Hz vsyncs as 30 Hz ticks. At 60 fps that is 1 >> 1 = 0 every frame, so the effects stall and a dying
# enemy replays its death until it is removed. Use the 30 Hz ticks crossed this frame instead (from the frame's vsync
# count [13439C]): identical at 30 fps, alternating 0/1 at 60 fps. The value is pre-doubled for the following shr.
SOURCE_PATCHES = [
    # sDrawGeom (A5F30): frames that rollback netplay plays again (runtime rb.c) are not drawn
    (0xA5F30, "L_000A5F30:;\n", "L_000A5F30:;\n    if (g_rb_skip) { c->esp = esp + 4; return; }\n    { extern void gt_strip_begin(void); gt_strip_begin(); }\n", 1),
    # its vertex loop (A6590..A6BE0) in C: runtime strips.c
    (0xA5F30, "L_000A658E:;\n", "L_000A658E:;\n    { extern int gt_verts(uint32_t, uint32_t); if (gt_verts(esp, edi)) goto L_000A6BE6; }\n", 1),
    (0xA5F30, "L_000A6BE6:;\n", "L_000A6BE6:;\n    { extern void gt_verts_done(void); gt_verts_done(); }\n", 1),
    # sFlushSubVertBuffer (A5D40; eax = vertex records, ecx = count): strips after an object's first skip the game's driver (runtime nv2a.c gt_strip)
    (0xA5D40, "L_000A5D40:;\n", "L_000A5D40:;\n    { extern int gt_strip(uint32_t, uint32_t); if (gt_strip(eax, ecx)) { c->esp = esp + 4; return; } }\n", 1),
    (0x95FB0, "b = (uint32_t)0x22u", "b = gt_frame_need()", 2),
    # 95FB0 stores the frame's time in [148218] once per frame, after the wait: gt_frame_end (runtime det.c) is the
    # frame boundary of deterministic mode and netplay (state hashes, input exchange).
    (0x95FB0, "L_00095FFB:;\n    WR32((uint32_t)(0x148218u), (uint32_t)(eax));",
     "L_00095FFB:;\n    WR32((uint32_t)(0x148218u), (uint32_t)(eax)); gt_frame_end();", 1),
    # B1750 (movie player) returns at once when any_level (2FC60) says a pad holds a button. In netplay pads change
    # only at frame ends and movies have none, so nobody could skip one: gt_net_skip_movie (runtime net.c) answers
    # "held" for every PC alike, and movies are skipped in netplay.
    (0xB1750, "L_000B1783:;\n    { uint32_t r = (uint32_t)(eax & eax);",
     "L_000B1783:;\n    if (gt_net_skip_movie()) eax = 1u;\n    { uint32_t r = (uint32_t)(eax & eax);", 1),
    (0x7A9E0, "eax = (uint32_t)(RD32((uint32_t)(0xBEB238u)));",
     "eax = (uint32_t)(((RD32(0x13439Cu) >> 1) - ((RD32(0x13439Cu) - RD32(0xBEB238u)) >> 1)) << 1);", 1),
    # 602A0 (DoOptions): confirming "Quit Game?" sets [BCDC40] = 1 and the game returns to the title screen.
    # gt_quit_game (runtime main.c) exits the program instead, unless GT_QUIT=title.
    (0x602A0, "WR32((uint32_t)(0xBCDC40u), (uint32_t)((uint32_t)0x1u));",
     "gt_quit_game(); WR32((uint32_t)(0xBCDC40u), (uint32_t)((uint32_t)0x1u));", 1),
    # 602A0 (DoOptions): 5F470 (menu esi, 1) returns the chosen item's action, kept in [esp+10] (0 = none) for the
    # menu's own switch. gt_options_action (runtime hle.c) sees it first: the "Recomp Settings" item it added to the
    # Tower Menu and the in-level Game Menu (action 7E) opens the recomp's settings page (invui.c) and becomes 0.
    (0x602A0, "L_000604E8:;\n", "L_000604E8:;\n    if (gt_options_action(RD32(esp + 0x10u))) WR32(esp + 0x10u, 0);\n", 1),
    # 94A80 (MBWorldSphereClip, the game's object/world culling): camera +0x5C = far distance, +0x60/+0x64 = the
    # horizontal planes of the original 4:3 view. Widescreen shows more to the sides, so x is scaled by g_cull_x
    # (1 / widescreen factor) and the far distance by g_cull_far (launcher draw distance).
    (0x94A80, "ST(0) = (ST(0)) + ((double)RDF32((uint32_t)(ecx + 0x5Cu)));",
     "ST(0) = (ST(0)) + ((double)RDF32((uint32_t)(ecx + 0x5Cu)) * g_cull_far / g_cull_zoom);", 1),
    (0x94A80, "ST(0) = (ST(0)) * ((double)RDF32((uint32_t)(ecx + 0x64u)));",
     "ST(0) = (ST(0)) * ((double)RDF32((uint32_t)(ecx + 0x64u)) * g_cull_x * g_cull_zoom);", 1),
    # Camera zoom out (GT_ZOOM): g_cull_zoom = 1 / zoom widens the sides, the top and bottom planes (+0x68/+0x6C) and
    # lengthens the far distance.
    (0x94A80, "ST(0) = (ST(0)) * ((double)RDF32((uint32_t)(ecx + 0x6Cu)));",
     "ST(0) = (ST(0)) * ((double)RDF32((uint32_t)(ecx + 0x6Cu)) * g_cull_zoom);", 1),
    # Top and bottom planes: the test is y * [+0x6C] >= z * [+0x68] + radius. Some objects have a radius far smaller
    # than their model (the stone slabs of the Tower's runestone circle): they vanished while half of them was still
    # on screen (GitHub #17). g_cull_pad (world units) is added to the radius for these two planes.
    (0x94A80, "ST(0) = (ST(0)) * ((double)RDF32((uint32_t)(ecx + 0x68u)));",
     "ST(0) = (ST(0)) * ((double)RDF32((uint32_t)(ecx + 0x68u))) + g_cull_pad;", 1),
    # 86F10 (SumnerSpeechEnd): after a new runestone's speech the game hides the portal in the middle of the Tower's rune
    # circle (exit 0x600, MBTreeSetAlpha 0xFF = hidden) so that Tower state 0x14 can fade it in. While runes (state 0x16) or
    # shards (0x18) are still missing there is no fade-in: the middle stayed black until the game was loaded again (GitHub
    # #17). The same place for shards hides its exit only when the set is complete. Hidden now only when the fade-in follows
    # (MBTreeSetAlpha does nothing for object 0).
    (0x86F10, "L_0008714D:;\n    { uint32_t t = eax;",
     "L_0008714D:;\n    { uint32_t t = RD32(0x137C0Cu) == 0x16u || RD32(0x137C0Cu) == 0x18u ? 0u : eax;", 1),
    # Frame-counted timers: the game decrements these once per frame, i.e. at 30 Hz on the Xbox. At 60 fps they ran out
    # twice as fast (enemies attacked twice as often; the player's timers halved). gt_dec30 (x86rt.h) subtracts the
    # 30 Hz ticks crossed this frame instead: exactly 1 per frame at 30 fps (unchanged), 0 or 1 at 60 fps.
    (0x3FB70, "L_0003FBC2:;\n    { uint32_t a = eax, r = (uint32_t)(a - 1);", "L_0003FBC2:;\n    { uint32_t a = eax, r = gt_dec30(a);", 1),   # do_enemy_attack: attack cooldown [enemy+2D4]
    (0x6A3F0, "L_0006A73B:;\n    { uint32_t a = eax, r = (uint32_t)(a - 1);", "L_0006A73B:;\n    { uint32_t a = eax, r = gt_dec30(a);", 1),   # player update: [player+0]
    (0x6A3F0, "L_0006AABB:;\n    { uint32_t a = eax, r = (uint32_t)(a - 1);", "L_0006AABB:;\n    { uint32_t a = eax, r = gt_dec30(a);", 1),   # player update: [player+A80]
    (0x6A3F0, "L_0006AFDE:;\n    { uint32_t a = eax, r = (uint32_t)(a - 1);", "L_0006AFDE:;\n    { uint32_t a = eax, r = gt_dec30(a);", 1),   # player update: [player+A84]
    # Found and fixed by BonfireOfDreams (Project Gauntlet VR): the frame counter [BEB24C] that drives the texture animations
    # (fires, colour-cycling lifts, crystals) counts 30 Hz ticks, not frames (gt_frames30, main.c): twice too fast at 60 fps.
    # ClockOncePerFrame is lifted once per entry.
    (0x2C700, "L_0002C8E2:;\n    { uint32_t a = eax, r = (uint32_t)(a + 1);", "L_0002C8E2:;\n    { uint32_t a = eax, r = (uint32_t)(a + gt_frames30());", 1),
    (0x2C750, "L_0002C8E2:;\n    { uint32_t a = eax, r = (uint32_t)(a + 1);", "L_0002C8E2:;\n    { uint32_t a = eax, r = (uint32_t)(a + gt_frames30());", 1),
    (0x2C7FD, "L_0002C8E2:;\n    { uint32_t a = eax, r = (uint32_t)(a + 1);", "L_0002C8E2:;\n    { uint32_t a = eax, r = (uint32_t)(a + gt_frames30());", 1),
    # DoTexModSub 1AC60 (speed <= 0 steps every call: fires) and DoSpecialTexmods 1AF60 skip their step on a frame without a tick.
    (0x1AC60, "L_0001AC81:;\n", "L_0001AC81:;\n    if (!g_tex_step) goto L_0001ACE1;\n", 1),
    (0x1AF60, "L_0001AF86:;\n", "L_0001AF86:;\n    if (!g_tex_step) goto L_0001AFBB;\n", 1),
    # Found and fixed by BonfireOfDreams (Project Gauntlet VR): 75A00 (the select screen's joins): any_start stops at the first pad
    # with a new START, so of players pressing it in the same frame only one got in. gt_join_all (hle.c) takes the others too.
    (0x75A00, "L_00075A11:;\n", "L_00075A11:;\n    c->esp = esp; gt_join_all(c);\n", 1),
    # Found and fixed by BonfireOfDreams (Project Gauntlet VR): 7A930 (DoProcessSkinFX) draws the effect's texture number + its step,
    # which starts at -1 until the first 30 Hz tick. Invulnerable starts its effect anew each frame, so at 60 fps half its frames
    # showed the texture before its own (Super Invulnerable's): white and gold in turn. No step below 0; the same at 30 fps.
    (0x7A930, "L_0007A98D:;\n", "L_0007A98D:;\n    if ((int32_t)eax < 0) eax = 0;\n", 1),
    # Warlocks (enemy type 0x18, Mansion) never vanished at 60 fps (GitHub issue 8). enemy_ai_control (45990) counts the
    # visible time [enemy+2D4] down by [BEB238] (60 Hz ticks this frame) and hides the enemy only when the timer goes BELOW 0;
    # a timer that lands on 0 starts a new visible time. At 30 fps the step is 2, so an odd timer (60 + rand 60) passes 0 and
    # the enemy hides. At 60 fps the step is 1 and every timer lands on 0: never hidden. The step is now 2 on each 30 Hz
    # tick (0 or 2 a frame at 60 fps, 2 at 30 fps as before), for the visible and for the hidden time.
    (0x45990, "L_00045AC6:;\n    ecx = (ecx & 0xFFFF0000u) | (uint16_t)(RD16((uint32_t)(0xBEB238u)));",
     "L_00045AC6:;\n    ecx = (ecx & 0xFFFF0000u) | (uint16_t)(gt_ticks30() * 2);", 1),
    (0x45990, "L_00045B06:;\n    eax = (eax & 0xFFFF0000u) | (uint16_t)(RD16((uint32_t)(0xBEB238u)));",
     "L_00045B06:;\n    eax = (eax & 0xFFFF0000u) | (uint16_t)(gt_ticks30() * 2);", 1),
    # 5DDA0 init_prefs resets the options block [BCDC20..BCDC3F] (sfx, music, stereo, ...) to defaults. The game reads
    # T:\GameOptions.opt only when a save loads and writes it only when a save is created, so audio changes were lost
    # at every start. gt_prefs_restore (runtime hle.c) loads the copy the host keeps up to date (gt_prefs_poll).
    (0x5DDA0, "    WR32((uint32_t)(0xBCDC3Cu), (uint32_t)(eax));\nL_0005DDE8:;",
     "    WR32((uint32_t)(0xBCDC3Cu), (uint32_t)(eax)); gt_prefs_restore();\nL_0005DDE8:;", 1),
    # 6EB50 player update -> PlayerCollideFloor (6BDA0, return 6F5EC). gt_floor_step (runtime hle.c): at 60 fps the
    # floor check gets the 30 fps step (move x2) and half its result is applied (GitHub issue #2: at ledges its
    # per-frame edge pull-back cancelled the whole 60 fps step). GT_FLOORLOG=1: debug log (gt_floor_dbg).
    (0x6EB50, "    esp -= 4; WR32(esp, 0x6F5ECu);", "    gt_floor_step(0, esp); gt_floor_dbg(0, esp, 0); esp -= 4; WR32(esp, 0x6F5ECu);", 1),
    (0x6EB50, "L_0006F5EC:;\n", "L_0006F5EC:;\n    gt_floor_dbg(1, esp, eax); gt_floor_step(1, esp);\n", 1),
    # The second PlayerCollideFloor call, in NewCamLimitPlayerDpos (5D040, return 5D27B; same arguments: player, &pos,
    # &move, radius, height, 1), re-checks the floor after the camera bounds trimmed the move. Same 60 fps step fix
    # (the arcade PC port patches both call sites of its floor step too).
    (0x5D040, "    esp -= 4; WR32(esp, 0x5D27Bu);", "    gt_floor_step(0, esp); esp -= 4; WR32(esp, 0x5D27Bu);", 1),
    (0x5D040, "L_0005D27B:;\n", "L_0005D27B:;\n    gt_floor_step(1, esp);\n", 1),
    # The player's item test (6CA50, return 6F2FB; player, &pos, &newpos, ...) runs on pos + move before the walls
    # clip the move. gt_item_step gives it the 30 fps reach at 60 fps (GitHub issue #5: Mausoleum crystal behind roots).
    (0x6EB50, "    esp -= 4; WR32(esp, 0x6F2FBu);", "    gt_item_step(0, esp); esp -= 4; WR32(esp, 0x6F2FBu);", 1),
    (0x6EB50, "L_0006F2FB:;\n", "L_0006F2FB:;\n    gt_item_step(1, esp);\n", 1),
    # Second item test in the same update (return 6F824; same first three arguments, larger radius).
    (0x6EB50, "    esp -= 4; WR32(esp, 0x6F824u);", "    gt_item_step(0, esp); esp -= 4; WR32(esp, 0x6F824u);", 1),
    (0x6EB50, "L_0006F824:;\n", "L_0006F824:;\n    gt_item_step(1, esp);\n", 1),
    # and PlayerCollideWalls (6BBA0; eax = &move, edi = &pos, stack: player, ...), return 6F545.
    (0x6EB50, "    esp -= 4; WR32(esp, 0x6F545u);", "    gt_walls_dbg(0, eax, edi, RD32(esp), 0); esp -= 4; WR32(esp, 0x6F545u);", 1),
    (0x6EB50, "L_0006F545:;\n", "L_0006F545:;\n    gt_walls_dbg(1, 0, 0, RD32(esp), eax);\n", 1),
]

# HD inventory UI (runtime/src/invui.c, GT_INVUI): the in-level item wheel is drawn by the host; the game's state
# machines (menus, timing, sounds) still run.  61530 mini_inventory_draw_label(port): in-level label, skipped.
# The full inventory panel (Tower menu, level-end progress screen: draw_inventory_panel 59420) is the game's own
# again (GitHub issue #3); 0.2.5 had hooked print_n_of_m 59030, disp_piece 59140 and animate_panel_piece 591F0.
_RET = "esp += 4; c->eax=eax; c->ecx=ecx; c->edx=edx; c->ebx=ebx; c->esp=esp; c->ebp=ebp; c->esi=esi; c->edi=edi; return;"
SOURCE_PATCHES += [
    (0x61530, "L_00061530:;\n", "if (invui_enabled()) { " + _RET + " }\nL_00061530:;\n", 1),
]

# HD shop (invui.c "HD Shop"): do_shopping 7F610 (edi = port) first lets the host set the cursor row and press one
# buy/sell button for this frame (the game's own buy/sell/exit code runs); write_shop_menu 7EEF0 (scroll list; its
# return value is the "scrolling" flag that blocks buy/sell, so 0), draw_shop_screen 80500 (scroll backgrounds and
# item icons) and show_gold 80A00 (gold pile) are not drawn. The "Shop" banner, column frames and stat bars stay.
SOURCE_PATCHES += [
    (0x7F610, "L_0007F610:;\n", "invui_shop_tick(c, edi, esp);\nL_0007F610:;\n", 1),
    (0x7EEF0, "L_0007EEF0:;\n", "if (invui_enabled()) { eax = 0; " + _RET + " }\nL_0007EEF0:;\n", 1),
    (0x80500, "L_00080500:;\n", "if (invui_enabled()) { " + _RET + " }\nL_00080500:;\n", 1),
    (0x80A00, "L_00080A00:;\n", "if (invui_enabled()) { " + _RET + " }\nL_00080A00:;\n", 1),
]

# HD HUD (invui.c "HD HUD"): with the HUD art present the host draws the player panels. MBDrawBlits 94490 skips the
# players' HUD blits (its loop already skips hidden ones at 94535) and MBDrawText 95B00 (cdecl: x, y, string) drops
# the player's name. The game's HUD code still runs, so its state and timing do not change.
SOURCE_PATCHES += [
    (0x94490, "L_00094535:;\n    if (!zf) { goto L_0009454D; }", "L_00094535:;\n    if (!zf || invui_hud_hide_blit(esi)) { goto L_0009454D; }", 1),
    (0x94490, "L_000945A8:;\n", "L_000945A8:;\n    if (invui_hud_hide_temp(edi)) { eax = RD32(0x13BD88u); goto L_000945B6; }\n", 1),
    (0x94490, "L_00094570:;\n", "L_00094570:;\n    if (invui_hud_hide_quad(edi)) { eax = RD32(0x13BD84u); goto L_0009457E; }\n", 1),
    (0x95B00, "L_00095B00:;\n", "if (invui_hud_hide_text(RD32(esp + 4), RD32(esp + 8), RD32(esp + 12))) { eax = 0; " + _RET + " }\nL_00095B00:;\n", 1),
]

# French and German texts (runtime/src/lang.c, GT_LANG): the functions every text goes through get the translation instead, and an
# accent (a character of its own) takes no width and is drawn over the letter before it.
SOURCE_PATCHES += [
    (va, "L_%08X:;\n" % va, "L_%08X:;\n    { extern uint32_t lang_text(uint32_t, int); uint32_t t = RD32(esp + %du), n = lang_text(t, %d); if (n != t) WR32(esp + %du, n); }\n" % (va, arg, lines, arg), 1)
    for va, arg, lines in ((0x95970, 4, 0), (0x95B00, 12, 0), (0x1FEB0, 4, 1), (0x1FF20, 4, 1), (0x1FFC0, 12, 1))
]
SOURCE_PATCHES += [
    (0x95970, "L_000959F5:;\n", "L_000959F5:;\n    { extern int lang_is_mark(uint32_t); if (lang_is_mark(esi)) { eax = 0; goto L_00095A76; } }\n", 1),
    (0xA8F30, "L_000956B1:;\n", "L_000956B1:;\n    { extern int lang_is_mark(uint32_t); extern void lang_mark(uint32_t, uint32_t, uint32_t, uint32_t);\n"
              "      if (!zf && lang_is_mark(eax)) lang_mark(esp, ebx, esi, edx); }\n", 1),
    (0x95B00, "L_00095C04:;\n", "L_00095C04:;\n    { extern void lang_fit(uint32_t, uint32_t, uint32_t); lang_fit(eax, edi, RD32(esp + 0x10u)); }\n", 1),
]

# Particles (9A740 DrawPsysSub, every flame): a particle was dropped when one of its two corners lay outside the original 4:3
# picture, past the original far distance, or was smaller than about a pixel of the console's picture. With the wide view,
# the zoom and the longer draw distance the fires went out at the sides and far away while their coals stayed. The bounds follow
# the view as in 94A80 above, a quarter wider (a flame at the edge must not vanish whole), the least size is a quarter.
SOURCE_PATCHES += [
    (0x9A740, "FCOM(c, ST(0), (double)RDF32((uint32_t)(ecx + 0x5Cu))); FPOP(c);",
     "FCOM(c, ST(0), (double)RDF32((uint32_t)(ecx + 0x5Cu)) * g_cull_far / g_cull_zoom); FPOP(c);", 1),
    (0x9A740, "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x148238u))); FPOP(c);",
     "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x148238u)) * 1.25 / (g_cull_x * g_cull_zoom)); FPOP(c);", 2),
    (0x9A740, "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x148244u))); FPOP(c);",
     "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x148244u)) * 1.25 / (g_cull_x * g_cull_zoom)); FPOP(c);", 2),
    (0x9A740, "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x148260u))); FPOP(c);",
     "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x148260u)) * 1.25 / (g_cull_zoom)); FPOP(c);", 2),
    (0x9A740, "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x148258u))); FPOP(c);",
     "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x148258u)) * 1.25 / (g_cull_zoom)); FPOP(c);", 2),
    (0x9A740, "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x148240u))); FPOP(c);",
     "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x148240u)) * 0.25); FPOP(c);", 1),
    (0x9A740, "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x14823Cu))); FPOP(c);",
     "FCOM(c, ST(0), (double)RDF32((uint32_t)(0x14823Cu)) * 0.25); FPOP(c);", 1),
]

# Particles (9A4E0 MBPsysStartFrame): their clock runs in 1/30 s. The game rounded each frame's time to whole ticks and threw the
# rest away: at 60 fps a frame is half a tick, right on the edge, so flames ran at twice their speed or stood still as the frame
# time wavered. The rest (12D090) is carried now. A frame longer than 9 ticks (loading, a screenshot) aged every flame of a
# camp fire (particles of 9 ticks) at once and the fire was out for a moment: from 4 ticks on, such a frame counts as one tick.
SOURCE_PATCHES += [
    (0x9A4E0, "b = (uint32_t)0x4C4B40u, ci = 0;", "b = (uint32_t)(RDF32(0x12D090u) * 1e7f), ci = 0;", 1),
    (0x9A4E0, "b = (uint32_t)0x8F0D180u, ci = 0;", "b = (uint32_t)40000000u, ci = 0;", 1),
]

# Particles (9B6F0 MBDrawPsys): new ones are written into a ring up to its end or up to the oldest one. With the newest in the
# last slot the writing goes on at the first, but the limit stayed the end: a second particle in the same tick ran over the
# oldest, the ring counted as one particle, and the whole flame went out and grew again (camp fires, 9 slots: about once
# a second or two). After the jump to the first slot the limit is the oldest particle. An empty ring (eax 0) keeps the end
# as its limit: with 0 the writing ran on into the data of other flames, which then hung in the air. (9B89B: the same code, entered later.)
SOURCE_PATCHES += [
    (0x9B6F0, "L_0009BB49:;\n", "L_0009BB49:;\n    if (eax) ebx = eax;\n", 1),
    (0x9B89B, "L_0009BB49:;\n", "L_0009BB49:;\n    if (eax) ebx = eax;\n", 1),
]

# sSetTexture A8050 (eax = texture id, bl = stage) returns without binding when the texture's record has no D3D texture, so
# the next object is drawn with whatever was bound last (the Archers' bow and shadow in Tower stone). gt_tex_repair
# (runtime hle.c) loads such a texture again first.
SOURCE_PATCHES += [
    (0xA8050, "L_000A8050:;\n", "c->esp = esp; gt_tex_repair(c, eax);\nL_000A8050:;\n", 1),
]

# HD player models (runtime/src/hdmesh.c): a skinned host mesh in place of a player's rigid body parts. Draw-only hooks,
# the game's own code runs unchanged: pbTraverseDrawObjects A9190 reports every node after its matrix push (A8D60, node
# in esi); pbDrawObject A4AB0 is bracketed at its two call sites (MBSetupObject 97680, drawSortObjSub2 97290) and
# pbTreeTraverse A9260 at its call site (96151).
SOURCE_PATCHES += [
    (0xA9190, "L_000A91CC:;\n", "L_000A91CC:;\n    hdm_node(esi);\n", 1),
    (0x16BF0, "L_00016BF0:;\n", "L_00016BF0:;\n    hdm_anim(RD32(esp + 4));\n", 1),
]
_HDM_ANY = [
    ("f_000A4AB0(c); eax=c->eax;", "hdm_part_begin(c); f_000A4AB0(c); hdm_part_end(c); eax=c->eax;"),
    ("f_000A9260(c); eax=c->eax;", "hdm_traverse(1); f_000A9260(c); hdm_traverse(0); eax=c->eax;"),
]

# ShopLoadData: invui.c gt_shop_rows puts the speed powerup into the list of goods.
SOURCE_PATCHES += [
    (0x7ED70, "L_0007EDC8:;\n", "L_0007EDC8:;\n    { extern uint32_t gt_shop_rows(uint32_t); eax = gt_shop_rows(eax); }\n", 1),
    # do_shopping gives the boost of the levels (type 7), not 9/10000 (a mark without speed); see gt_shop_rows.
    (0x7F610, "L_0007FBA9:;\n    { uint32_t t = (uint32_t)0x10000u;", "L_0007FBA9:;\n    { uint32_t t = (uint32_t)0x0u;", 1),
    (0x7F610, "L_0007FBB3:;\n    { uint32_t t = (uint32_t)0x9u;", "L_0007FBB3:;\n    { uint32_t t = (uint32_t)0x7u;", 1),
    (0x634D0, "L_000634E2:;\n", "L_000634E2:;\n    { extern void gt_speed_merge(uint32_t); gt_speed_merge(ebp); }\n", 1),
]

# Familiar choice (runtime familiar.c). Four more model slots, one per player. The game has three tables of 21 slots:
# the slot table B88660 (count, then 16 bytes a slot), the names BA6980 (32 bytes) and the background loads BA6C20 (24
# bytes; the lock marks BA6E20 follow at once, and level A1 with 25 slots wrote over them). They move to the free memory
# behind the image: BFD000, BFD800, BFDC00 (names and loads in SOURCE_PATCHES_ANY). The limit goes from 21 to 29, and the game's memory arena (A0A80) grows from 24 MB by the slots' 1.5 MB, so levels have
# as much as before.
SOURCE_PATCHES += [
    (0xA4580, "0xB88660u", "0xBFD000u", 2),
    (0xA45A0, "0xB88660u", "0xBFD000u", 1),
    (0x968F0, "b = (uint32_t)0x15u, ci = 0;", "b = (uint32_t)0x1Du, ci = 0;", 1),
    (0xA0A80, "(uint32_t)0x1800000u", "(uint32_t)0x1980000u", 2),
    (0x64890, "L_00064936:;\n", "L_00064936:;\n    { extern void gt_fam_setup(X86Context *, uint32_t); gt_fam_setup(c, esp); }\n", 1),
    # load_player (65A10), after its InitPlayerMissiles call (levels only: the Tower keeps what was there); esi = the player
    (0x65A10, "L_00065AEE:;\n", "L_00065AEE:;\n    { extern void gt_fam_init(X86Context *, uint32_t, uint32_t); gt_fam_init(c, esp, esi); }\n", 1),
    # PlayerHasAllCrystals (every gate asks it when it is touched): the cheat GT_CRYSTALS fills the counts first (hle.c)
    # and AnyPlayerHasAllGargItems (the gates for fangs, feathers and claws)
    (0x86740, "L_00086740:;\n", "L_00086740:;\n    { extern void gt_crystals(void); gt_crystals(); }\n", 1),
    (0x863D0, "L_000863D0:;\n", "L_000863D0:;\n    { extern void gt_crystals(void); gt_crystals(); }\n", 1),
    # PlayerProcessFamiliar: where the animal flies (class data +164) comes from the animal's class, not from the hero's
    (0x63200, "0xBB4EE0u", "0xBFD5C0u", 11),
    (0x63200, "L_00063200:;\n", "L_00063200:;\n    { extern void gt_fam_data(uint32_t); gt_fam_data(RD32(esp + 4u)); }\n", 1),
    (0x64EC0, "L_00064EC0:;\n", "L_00064EC0:;\n    { extern void gt_fam_texmods(X86Context *, uint32_t, uint32_t, int); gt_fam_texmods(c, esp, RD32(esp + 4u), 0); }\n", 1),
    (0x64F10, "L_00064F10:;\n", "L_00064F10:;\n    { extern void gt_fam_texmods(X86Context *, uint32_t, uint32_t, int); gt_fam_texmods(c, esp, RD32(esp + 4u), 1); }\n", 1),
    # Sumner's own menu (HintMenu 61310, "How Can I Help You?"): one more entry, "Familiar"; picking it leaves the menu as B does
    (0x61310, "L_0006136D:;\n", "L_0006136D:;\n    { extern void gt_fam_menu(uint32_t); gt_fam_menu(edx); }\n", 1),
    (0x602A0, "L_00060E84:;\n", "L_00060E84:;\n    { extern int gt_fam_pick(uint32_t, uint32_t); if (gt_fam_pick(RD32(esp + 0x10u), ebx)) WR32(esp + 0x10u, 0xFFFFFFFFu); }\n", 1),
]

# Items with a player count (4D3F0 show_item) and the pick-up by enemies that needs a second player (4EBCA): hle.c gt_item_players.
SOURCE_PATCHES += [
    (0x4D3F0, "ecx = (uint32_t)(RD32((uint32_t)(0xBD4D68u)));", "{ extern uint32_t gt_item_players(uint32_t, uint32_t); ecx = gt_item_players(RD32(0xBD4D68u), eax); }", 1),
    (0x4EB50, "uint32_t a = RD32((uint32_t)(0xBD4D68u)), b = (uint32_t)0x1u", "extern uint32_t gt_item_players(uint32_t, uint32_t); uint32_t a = gt_item_players(RD32(0xBD4D68u), 0), b = (uint32_t)0x1u", 1),
]

# Patches for code that the lifter emits in several functions (jump-table cases of one large function are lifted as
# functions of their own, so the same call site exists in each): applied wherever the text occurs.
SOURCE_PATCHES_ANY = [
    ("L_0002D012:;\n", "L_0002D012:;\n    { extern void gt_spell(uint32_t, uint32_t); gt_spell(edi, RD32(esp + 0x24u)); }\n"),   # StartMissile's end: spells give light
    ("L_0007328F:;\n", "L_0007328F:;\n    { extern void gt_spell(uint32_t, uint32_t); gt_spell(edi, (RD32(esp + 0x10u) - 0xBB4F60u) / 0x6140u + 1); }\n"),   # DoPlyrSfxSub: strong attacks
    # Player item pickup (GitHub issue #5). The walking states test items (6CA50, return 71F05; player, &pos,
    # &probe, ...) at pos + move * 2 * [player+0x9B4]: the reach grows with the move of one frame, so at 60 fps it
    # was 1.78 instead of 2.38 (measured on the Mausoleum crystal behind the roots, which the walls keep 2+ away).
    # gt_item_step doubles the probe offset on 1-tick frames and restores it after the call.
    ("    esp -= 4; WR32(esp, 0x71F05u);", "    gt_item_step(0, esp); esp -= 4; WR32(esp, 0x71F05u);"),
    ("L_00071F05:;\n", "L_00071F05:;\n    gt_item_step(1, esp);\n"),
    # Item timers in boss fights (GitHub issue #10). The player's item update (634D0, loop at 63642) takes
    # dt * 3.0 ([114690]) off a running item's time while a boss fight is on ([BED088] >= 0, [1341FC] != 0,
    # [134200] == 0), and plain dt elsewhere. Cheat GT_BOSSTIMER=1 (runtime hle.c: g_item_boss_x1): dt there too.
    ("L_000636AE:;\n    ST(0) = (ST(0)) * (RDF64((uint32_t)(0x114690u)));",
     "L_000636AE:;\n    ST(0) = (ST(0)) * (g_item_boss_x1 ? 1.0 : RDF64((uint32_t)(0x114690u)));"),
]
SOURCE_PATCHES_ANY += _HDM_ANY
SOURCE_PATCHES_ANY += [("0xBA6980u", "0xBFD800u"), ("0xBA699Fu", "0xBFD81Fu")]   # the model slots' names and loads: see "Familiar choice"
SOURCE_PATCHES_ANY += [(f"0xBA6C{x:X}u", f"0xBFDC{x - 0x20:02X}u") for x in range(0x20, 0x38, 4)]


# Hot math helpers (about 30% of the game thread in the Tower with four players): their x87 stack lives in C locals
# instead of c->st / c->top, so the compiler keeps the values in registers. Same operations in the same order. Every one
# has a fixed stack depth per label and calls nothing but the functions in FPU_EFFECT (va -> change of the depth).
FPU_LOCAL = {0x8F2F0, 0x8F330, 0x8F360, 0x8F390, 0x8F3C0, 0x8F3F0, 0x8F420, 0x8F450, 0x8F480, 0x8F4B0, 0x8F540, 0x8F680,
             0x8F730, 0x8FB00, 0xA17C0, 0xB7CAC}
FPU_EFFECT = {0xB7CAC: -1, 0x8F2D0: 0}


# Small enough to go into their callers (funcs.h), callees first.
INLINE = [0xB7CAC, 0x8F2B0, 0x8F2D0, *sorted(FPU_LOCAL - {0xB7CAC})]


REGS8 = ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi")
_SAVE = " ".join(f"c->{r}={r};" for r in REGS8)
_LOAD = " ".join(f"{r}=c->{r};" for r in REGS8)


def inline_calls(code):
    """Calls of INLINE functions hand over the registers themselves. Every other register read from the context goes
    through RV (funcs.h): one 4-byte load each. Merged into 8 or 16 bytes they stall behind the 4-byte stores just
    made on the other side of the call (no store forwarding), about a sixth of the game thread's time."""
    for va in INLINE:
        # (fpu_locals puts the FPU stack's save and restore right around the call)
        code = re.sub(re.escape(_SAVE) + rf"([^\n]*?) f_{va:08X}\(c\);([^\n]*?) " + re.escape(_LOAD),
                      lambda m: f"{m.group(1)} fi_{va:08X}(c, " + ", ".join("&" + r for r in REGS8) + f");{m.group(2)}", code)
    return re.sub(r"\b(e[a-z]{2})=c->\1\b", r"\1=RV(c->\1)", code)


def inline_def(va, code):
    head, body = code.split("\n", 1)
    if head != f"void f_{va:08X}(X86Context *c) {{":
        raise SystemExit(f"inline {va:X}: {head}")
    for r in REGS8:
        body = body.replace(f"{r}=RV(c->{r})", f"{r}=*r_{r}", 1).replace(f"c->{r}={r};", f"*r_{r}={r};")
    if re.search(r"c->e[a-z]{2}\b", body):
        raise SystemExit(f"inline {va:X}: still uses the context's registers")
    return (f"static inline __attribute__((always_inline)) void fi_{va:08X}(X86Context *c, "
            + ", ".join(f"uint32_t *r_{r}" for r in REGS8) + ") {\n" + body)


def fpu_locals(va, code):
    def bad(why):
        raise SystemExit(f"fpu_locals {va:X}: {why}")
    used, depth_at, depth, out = set(), {}, 0, []

    def name(i):
        used.add(i)
        return f"f_{'m' if i < 0 else 'p'}{abs(i)}"

    def join(label, d):
        if depth_at.setdefault(label, d) != d:
            bad(f"depth differs at {label}")

    def save(d):   # the values still on the stack, back to the context ("@" is filled in once every use is known)
        return f"@SAVE{d}@"

    head, body = code.split("\nL_", 1)
    for line in ("L_" + body).split("\n"):
        m = re.match(r"(L_[0-9A-F]+):;$", line)
        if m:
            if depth is None:
                depth = depth_at.get(m.group(1))
                if depth is None:
                    bad(f"nothing reaches {m.group(1)} before it")
            join(m.group(1), depth)
            out.append(line)
            continue
        if depth is None:
            if line.strip() != "}":
                bad(f"code after a jump: {line}")
            out.append(line)
            continue
        new, pos = "", 0
        for t in re.finditer(r"FPUSH\(c, |FPOP\(c\)|\bST\((\d)\)|goto (L_[0-9A-F]+)|return;|f_([0-9A-F]{8})\(c\)|c->(?:st|top)\b|FXAM|FXCH", line):
            if t.start() < pos:
                continue
            new += line[pos:t.start()]
            pos, x = t.end(), t.group(0)
            if x.startswith("FPUSH"):
                n = 1
                while n:
                    n += {"(": 1, ")": -1}.get(line[pos], 0)
                    pos += 1
                arg = re.sub(r"\bST\((\d)\)", lambda k: name(depth - int(k.group(1))), line[t.end():pos - 1])
                depth += 1
                new += f"{name(depth)} = {arg}"
            elif x == "FPOP(c)":
                if not re.search(r"(^|[;{}])\s*$", line[:t.start()]) or line[pos] != ";":
                    bad(f"value of a pop: {line}")
                name(depth)
                depth -= 1
                new += "(void)0"
            elif t.group(1):
                new += name(depth - int(t.group(1)))
            elif t.group(2):
                join(t.group(2), depth)
                new += x
            elif x == "return;":
                new += save(depth) + " return;"
            elif t.group(3):
                callee = int(t.group(3), 16)
                if callee not in FPU_EFFECT:
                    bad(f"calls {callee:X}")
                new += save(depth) + " " + x + f"; c->top = (c->top + {FPU_EFFECT[callee] + depth}) & 7"
                depth += FPU_EFFECT[callee]
            else:
                bad(f"unknown: {line}")
        out.append(new + line[pos:])
        if re.match(r"\s*(goto L_\w+;|.*\breturn;)$", line):
            depth = None
    text = "\n".join(out)
    lo, hi = min(used, default=0), max(used, default=0)

    def saved(m):   # slot i is c->st[(top at entry - i) & 7]
        d = int(m.group(1))
        return "".join(f"c->st[(c->top - {i}) & 7] = {name(i)}; " for i in range(lo, d + 1) if i in used) + f"c->top = (c->top - {d}) & 7;"
    text = re.sub(r"@SAVE(-?\d+)@", saved, text)
    decl = "".join(f" {name(i)} = " + (f"c->st[(c->top - {i}) & 7]" if i <= 0 else "0") + "," for i in range(lo, hi + 1) if i in used)
    if hi - lo > 7:
        bad("stack too deep")
    return head + ("\n    double" + decl[:-1] + ";" if decl else "") + "\n" + text


def source_patch(va, code):
    for old, new in SOURCE_PATCHES_ANY:
        code = code.replace(old, new)
    for pva, old, new, n in SOURCE_PATCHES:
        if pva == va:
            if code.count(old) != n:
                raise SystemExit(f"source patch {pva:X}: expected {n} x {old!r}, found {code.count(old)}")
            code = code.replace(old, new)
    code = fpu_locals(va, code) if va in FPU_LOCAL else code
    # writes to the stack do not mark their page (x86rt.h SWR32): two thirds of all writes; rollback always compares the threads' stacks
    return re.sub(r"\b(WRF?(?:8|16|32|64|128)\((?:\(uint32_t\)\()?esp\b)", r"S\1", code)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("xbe")
    ap.add_argument("out")
    ap.add_argument("--seeds", help="match_pdb.py output; exact/moved rows become seeds")
    ap.add_argument("--per-file", type=int, default=600)
    args = ap.parse_args()

    xbe = Xbe(args.xbe)
    u32 = lambda o: struct.unpack_from("<I", xbe.data, o)[0]
    entry = u32(0x128) ^ 0xA8FC57AB
    prog = Program(xbe)

    extra = set()
    if args.seeds:
        for line in open(args.seeds, encoding="utf-8"):
            va, _size, _name, _mod, status = line.rstrip("\n").split("\t")
            if status in ("exact", "moved"):
                extra.add(int(va, 16))
    extra_file = os.path.join(HERE, "seeds_extra.txt")  # missed indirect targets (oracle / runtime logs)
    if os.path.exists(extra_file):
        for line in open(extra_file):
            line = line.split("#")[0].strip()
            if line:
                extra.add(int(line, 16))
    strong = {entry} | {s for s in extra if prog.is_code(s)}
    weak = find_seeds(prog) - strong
    starts = strong | weak
    print(f"seeds: {len(strong)} strong, {len(weak)} weak")

    funcs = {}
    rejected = set()
    work = [(s, True) for s in sorted(strong)] + [(s, False) for s in sorted(weak)]
    work.reverse()  # strong first
    while work:
        s, is_strong = work.pop()
        if s in funcs or (s in rejected and not (is_strong or s in strong)):
            continue
        is_strong = is_strong or s in strong  # a strong seed reached first as a weak immediate stays strong
        rejected.discard(s)
        f = discover(prog, s, starts)
        if not is_strong and is_junk(f):
            rejected.add(s)
            continue
        funcs[s] = f
        for t in f.calls | f.tails:
            if t not in funcs and prog.is_code(t):
                starts.add(t)
                work.append((t, True))
        for t in f.imms:
            if t not in funcs and t not in rejected and plausible(prog, t):
                starts.add(t)
                work.append((t, False))
    starts -= rejected
    print(f"rejected weak seeds: {len(rejected)}")
    # Second pass: jumps to starts discovered later become tail calls.
    for s in list(funcs):
        funcs[s] = discover(prog, s, starts)
    print(f"functions: {len(funcs)}, instructions: {sum(len(f.insns) for f in funcs.values())}")

    os.makedirs(args.out, exist_ok=True)
    unimpl = collections.Counter()
    order = sorted(funcs)
    with open(os.path.join(args.out, "funcs.h"), "w") as h:
        h.write('#pragma once\n#include "x86rt.h"\n')
        h.write("#define RV(r) (*(const volatile uint32_t *)&(r))   /* see inline_calls in lift.py */\n")
        for s in order:
            h.write(f"void f_{s:08X}(X86Context *c);\n")
        for s in INLINE:   # fi_*: the same function as f_*, where the compiler can put it into its callers
            h.write(inline_def(s, inline_calls(source_patch(s, Emitter(prog, funcs[s], starts).run()))) + "\n")
    nfiles = 0
    for i in range(0, len(order), args.per_file):
        with open(os.path.join(args.out, f"f_{nfiles:03}.c"), "w") as o:
            o.write('#include "funcs.h"\n#pragma clang diagnostic ignored "-Wunused-label"\n'
                    '#pragma clang diagnostic ignored "-Wunused-variable"\n\n')
            for s in order[i : i + args.per_file]:
                em = Emitter(prog, funcs[s], starts)
                o.write(inline_calls(source_patch(s, em.run())))
                o.write("\n\n")
                unimpl.update(em.unimpl)
        nfiles += 1
    with open(os.path.join(args.out, "functable.c"), "w") as o:
        o.write('#include "funcs.h"\n\nconst struct { uint32_t va; GuestFunc fn; } g_functable[] = {\n')
        for s in order:
            o.write(f"    {{0x{s:08X}u, f_{s:08X}}},\n")
        o.write(f"}};\nconst uint32_t g_functable_count = {len(order)};\n")
    names = {}
    if args.seeds:
        for line in open(args.seeds, encoding="utf-8"):
            va, _size, name, _mod, status = line.rstrip("\n").split("\t")
            if status in ("exact", "moved"):
                names[int(va, 16)] = name
    with open(os.path.join(args.out, "functions.tsv"), "w", encoding="utf-8") as o:
        for s_ in order:
            f = funcs[s_]
            ins_ = [i for i in f.insns.values() if i is not None]
            has_fs = any("fs:" in i.op_str for i in ins_)
            indirect = any(i.mnemonic in ("call", "jmp") and i.operands and i.operands[0].type != X.X86_OP_IMM
                           and i.address not in f.tables for i in ins_)
            leaf = not f.calls and not f.tails and not indirect and not has_fs and None not in f.insns.values()
            o.write(f"{s_:08X}\t{len(ins_)}\t{len(f.calls)}\t{int(has_fs)}\t{int(indirect)}\t{int(leaf)}\t"
                    f"{names.get(s_, '')}\n")
    with open(os.path.join(args.out, "lift_report.txt"), "w") as o:
        o.write(f"functions {len(funcs)}\nfiles {nfiles}\n")
        o.write(f"jump tables {sum(len(f.tables) for f in funcs.values())}\n")
        o.write("unimplemented:\n")
        for k, v in unimpl.most_common():
            o.write(f"  {k} {v}\n")
    covered = set()
    for f in funcs.values():
        for va, ins in f.insns.items():
            if ins is not None:
                covered.update(range(va, va + ins.size))
    tva, tsize = next((va, rs) for n, va, rs in prog.code if n == ".text")
    hit = sum(1 for a in covered if tva <= a < tva + tsize)
    gaps, a = [], tva
    while a < tva + tsize:
        if a in covered:
            a += 1
            continue
        b = a
        while b < tva + tsize and b not in covered:
            b += 1
        raw = prog.xbe.read(a, b - a)
        if raw.strip(bytes([0xCC, 0x90])):
            gaps.append((b - a, a))
        a = b
    gaps.sort(reverse=True)
    with open(os.path.join(args.out, "lift_report.txt"), "a") as o:
        o.write(f"text coverage {hit}/{tsize} ({100 * hit / tsize:.1f}%)\nlargest gaps:\n")
        for size, va in gaps[:200]:
            o.write(f"  {va:08X} {size:6X} {prog.xbe.read(va, 8).hex()}\n")
    print(f"text coverage {100 * hit / tsize:.1f}%, {len(gaps)} non-padding gaps")
    print(f"files: {nfiles}, unimplemented sites: {sum(unimpl.values())}")
    print("top unimplemented:", unimpl.most_common(25))


if __name__ == "__main__":
    main()
