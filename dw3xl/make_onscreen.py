"""Generates a bigger onscreen-capacity section from the user's 128 Onscreen pnach section.

  python -I make_onscreen.py <pnach> <capacity> <out pnach section file>

The 128 option (Claude limit / Codex 128-slot base) moves the game's render slots from the
native 28 people (0x1C) + horses (to 0x2A) + others (to 0x2F) to 128 + 14 + 5. Every value in it
that depends on the people capacity C is rewritten here for the selected capacity:

  slot counts      0x80 -> C, 0x8E -> C+14, 0x92 -> C+18, 0x93 -> C+19 (= S slots), 0x7F -> C-1
  hit lists        2C entries of 8 bytes: slti 0x100 -> 2C, +0x800 -> 16C, stride 0x804 -> 16C+4,
                   multiplier 0x201 -> 4C+1; the two lists move from bss 0x302800 (they would
                   overrun 0x303C00) to expanded RAM at LISTS
  slot records     S x 0x2150; last-record offset (C+18) x 0x2150; the allocation holds one mirror
                   of the records per 64 people, for the hit-flag mask words (C/64 words)
  render entries   S x 0x70 block (pointer at 0x302620), last entry (C+18) x 0x70, C x 0x70 offsets
  draw buffers     two frames of C x 0x140 at 0x05B80000 / 0x05BB0000 (0x30000 apart)
  stack            one function's frame 0xC0 + 4C (array above the saved registers)
The mask code caves (0x302400-0x3025BC) are regenerated for C/64 words.
"""
import re
import struct
import sys

LISTS = 0x06100000           # new home of the two hit lists (2 x (16C + 4) bytes)
# The 128 option keeps two frames of per-character draw packets at fixed 0x05B80000 (A) and
# 0x05BB0000 (B), inside the game heap (0x02000000-0x06000000). With 192 slots the heap grows
# about 3 MB (hit-flag mirrors) and its blocks reach 0x05D4xxxx, so heap objects and these
# buffers overwrote each other (corrupt officer health-bar packets stalled VIF1 and the rest of
# the frame, HUD included, was lost every other frame). They move to expanded RAM.
# The game adds the player's own data block (0x481740, and 0x14810 more for player 2) to these
# addresses, so the packets really start 0x481740 above DRAW_BASE: at 0x06181740, clear of the
# frame packet buffers at 0x06400000.
DRAW_BASE = 0x05D00000       # A; B = A + 0x30000 (the code adds 0x30000 itself in one place)
PLAYER_STEP = 0x14810        # player 2's packets sit this far above player 1's
# Past 204 people a frame of draw packets no longer fits the 16-bit xori that flips between the two
# frames: a frame then takes BIG_FRAME bytes (a shift by BIG_SHIFT) and B sits BIG_GAP above A.
# Each of the four blocks (A and B, two frames each) must also hold player 2's copy, which starts
# PLAYER_STEP into it: with 0x20000 a block, player 2's packets were set up on top of player 1's
# second frame, and every health bar drawn from it sent VIF1 garbage (the rest of that frame, HUD
# included, was lost every other frame; with soldiers' bars switched on, most of the picture).
# Player 1's and player 2's packets still share the tail of a block when more than 262 people are
# on screen, so the set-up loop now does player 2 first and player 1 last (REVERSE_PLAYERS): in a
# one-player battle all 300 are intact, and two players have 150 each, which never meet.
BIG_SHIFT = 18
BIG_FRAME, BIG_GAP = 1 << BIG_SHIFT, 2 << BIG_SHIFT
REVERSE_CAVE = 0x06068600
# With more than 3 mask words the mask caves outgrow their places at 0x302400-0x30261F and move here.
CAVES_BIG = 0x06068000
OLD_CAVES = (0x302400, 0x302440, 0x302480, 0x3024C0, 0x302500, 0x302560)
LIST_SITES = {0x113E18: 3, 0x115950: 3, 0x116544: 3, 0x1168FC: 3, 0x116A08: 4}  # lui reg,0x30 -> reg
RECORD = 0x2150
ENTRY = 0x70
DRAW = 0x140


def section_lines(path, title):
    out, cur = [], False
    for line in open(path, encoding='utf-8', errors='replace'):
        s = line.strip()
        if s.startswith('['):
            cur = s == '[' + title + ']'
            continue
        if cur and s.lower().startswith('patch='):
            f = [x.strip() for x in s.split('//')[0][6:].split(',')]
            out.append((int(f[0]), int(f[2], 16) & 0x0FFFFFFF, f[3], int(f[4], 16)))
    return out


def lui_ori(reg_hi, reg_lo, value):
    hi, lo = value >> 16, value & 0xFFFF
    return hi, lo


def i_type(op, rs, rt, imm):
    return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)


def r_type(rs, rt, rd, sa, funct):
    return (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | funct


# registers
ZERO, AT, V0, V1, A0, A1, A3, T1, T2, S1, S4, S5, SP = 0, 1, 2, 3, 4, 5, 7, 9, 10, 17, 20, 21, 29


def lui(rt, imm): return i_type(0x0F, 0, rt, imm)
def ori(rt, rs, imm): return i_type(0x0D, rs, rt, imm)
def addiu(rt, rs, imm): return i_type(0x09, rs, rt, imm)
def sltiu(rt, rs, imm): return i_type(0x0B, rs, rt, imm)
def addu(rd, rs, rt): return r_type(rs, rt, rd, 0, 0x21)
def subu(rd, rs, rt): return r_type(rs, rt, rd, 0, 0x23)
def sll(rd, rt, sa): return r_type(0, rt, rd, sa, 0x00)
def sd(rt, base, off=0): return i_type(0x3F, base, rt, off)
def ld(rt, base, off=0): return i_type(0x37, base, rt, off)
def sq(rt, base, off=0): return i_type(0x1F, base, rt, off)
def lq(rt, base, off=0): return i_type(0x1E, base, rt, off)
def bnez(rs, here, target): return i_type(0x05, rs, 0, (target - here - 4) >> 2)
def b(here, target): return i_type(0x04, 0, 0, (target - here - 4) >> 2)
def j(target): return (0x02 << 26) | ((target >> 2) & 0x3FFFFFF)
NOP = 0
def OR(rd, rs, rt): return r_type(rs, rt, rd, 0, 0x25)
def dsllv(rd, rt, rs): return r_type(rs, rt, rd, 0, 0x14)
def move(rd, rs): return addu(rd, rs, ZERO)


def li16(reg, value):
    """li for a value up to 16 bits: addiu while it fits a signed immediate, ori above that."""
    assert 0 <= value <= 0xFFFF
    return addiu(reg, ZERO, value) if value <= 0x7FFF else ori(reg, ZERO, value)


def load_const(reg, value):
    return [lui(reg, value >> 16), ori(reg, reg, value & 0xFFFF)]


def mask_caves(words, mirror, where=None):
    """Code caves for the per-record hit-flag mask: word k of a record lives at record + k*mirror.
    where: old cave address -> new address, when the caves move (they are then roomier too)."""
    caves = {}
    big = where is not None
    where = where or {a: a for a in OLD_CAVES}
    # Zeroing caves: (address, base register, also clear word 0, return address).
    for at, base, clear0, back in ((0x302400, S1, False, 0x10112C), (0x302440, S1, True, 0x100EA0),
                                   (0x302480, S1, True, 0x101130), (0x3024C0, 16, True, 0x115BE8)):
        code = [addiu(SP, SP, -0x10), sq(AT, SP)]
        if clear0:
            code.append(sd(ZERO, base))
        for k in range(1, words):
            code += load_const(AT, k * mirror) + [addu(AT, AT, base), sd(ZERO, AT)]
        code += [lq(AT, SP), j(back), addiu(SP, SP, 0x10)]
        assert len(code) <= (64 if big else 16), hex(at)
        caves[where[at]] = code
    # Read cave (0x101010 jumps here): v0 = mask word for bit s4 of record s1; s5 = 1 << (s4 & 63).
    at = 0x302500
    code = [sltiu(V0, S4, 0x40), NOP, dsllv(S5, V1, S4)]   # bnez patched below
    tails = []
    for k in range(1, words):
        tails.append((k, len(code)))
        code += [sltiu(V0, S4, 0x40 * (k + 1)), NOP, NOP] if k < words - 1 else []
    # Layout: test chain, then one block per word.
    blocks = {}
    body = []
    def block(k):
        if k == 0:
            return [ld(V0, S1), j(0x101018), NOP]
        return load_const(V0, k * mirror) + [addu(V0, S1, V0), ld(V0, V0), j(0x101018), NOP]
    # chain: if s4 < 64 -> w0; if s4 < 128 -> w1 ... else last word
    chain = []
    for k in range(words - 1):
        chain += [sltiu(V0, S4, 0x40 * (k + 1)), ('bnez', V0, k), dsllv(S5, V1, S4) if k == 0 else NOP]
    order = [words - 1] + list(range(words - 1))  # fall through to the last word
    code = list(chain)
    for k in order:
        blocks[k] = len(code)
        code += block(k)
    code = [i_type(0x05, w[1], 0, blocks[w[2]] - n - 1) if isinstance(w, tuple) else w for n, w in enumerate(code)]
    if words == 1:
        code = [dsllv(S5, V1, S4)] + block(0)
    assert len(code) <= (64 if big else 24), len(code)
    caves[where[at]] = code
    # Set cave (0x1010A0 jumps here): record word |= s5, then back to 0x1010BC.
    at = 0x302560
    code = [addiu(SP, SP, -0x10), sq(AT, SP)]
    chain_at = len(code)
    for k in range(words - 1):
        code += [sltiu(AT, S4, 0x40 * (k + 1)), ('bnez', AT, k), NOP]
    blocks = {}
    for k in [words - 1] + list(range(words - 1)):
        blocks[k] = len(code)
        if k == 0:
            code += [move(AT, S1), ('b', 'join'), NOP]
        else:
            code += load_const(AT, k * mirror) + [('b', 'join'), addu(AT, S1, AT)]
    join = len(code)
    code += [ld(V0, AT), OR(V0, V0, S5), sd(V0, AT), lq(AT, SP), j(0x1010BC), addiu(SP, SP, 0x10)]
    out = []
    for n, w in enumerate(code):
        if isinstance(w, tuple) and w[0] == 'bnez':
            out.append(i_type(0x05, w[1], 0, blocks[w[2]] - n - 1))
        elif isinstance(w, tuple) and w[0] == 'b':
            out.append(i_type(0x04, 0, 0, join - n - 1))
        else:
            out.append(w)
    assert len(out) <= (64 if big else 48), len(out)
    caves[where[at]] = out
    return caves


def large_masks(words, where):
    # A full mirror per mask word would consume 53 MB per player. Slot addresses are at
    # least 0x2150 apart in the game heap (below 0x06000000), so each has a unique 8 KB
    # page number. Map it to a sparse page at 0x0C000000..0x0EFFFFFF, keeping word 0
    # in the slot itself. Save states already omit untouched pages.
    def page(reg, base):
        return [r_type(0, base, reg, 13, 2), ori(reg, reg, 0xC000), sll(reg, reg, 12)]
    def index(reg):
        return [r_type(0, S4, reg, 6, 2), sll(reg, reg, 3)]
    caves = {}
    for at, base, clear0, back in ((0x302400, S1, False, 0x10112C), (0x302440, S1, True, 0x100EA0),
                                   (0x302480, S1, True, 0x101130), (0x3024C0, 16, True, 0x115BE8)):
        code = [addiu(SP, SP, -16), sq(AT, SP)] + page(AT, base)
        if clear0:
            code.append(sd(ZERO, base))
        code += [sd(ZERO, AT, k * 8) for k in range(1, words)]
        caves[where[at]] = code + [lq(AT, SP), j(back), addiu(SP, SP, 16)]
    # movz selects the slot for bit indices 0..63. S5 becomes the bit mask in the delay slot.
    caves[where[0x302500]] = (page(V0, S1) + index(S5) +
        [addu(V0, V0, S5), r_type(S1, S5, V0, 0, 10), ld(V0, V0), j(0x101018), dsllv(S5, V1, S4)])
    caves[where[0x302560]] = ([addiu(SP, SP, -16), sq(AT, SP)] + page(AT, S1) + index(V0) +
        [addu(AT, AT, V0), r_type(S1, V0, AT, 0, 10), ld(V0, AT), OR(V0, V0, S5),
         sd(V0, AT), lq(AT, SP), j(0x1010BC), addiu(SP, SP, 16)])
    return caves


def generate(pnach, C):
    assert C in (128, 192, 236, 300, 600, 1000)
    S = C + 19
    large = C >= 600
    words = (C + 63) // 64
    mirror = S * RECORD
    # Two frames in a row no longer fit below player 2's packets (or, past 204 people, the 16-bit xori).
    big = 2 * DRAW * C > PLAYER_STEP
    shift = 19 if large else BIG_SHIFT
    frame_stride = 1 << shift if big else DRAW * C
    gap = 2 * frame_stride if big else 0x30000
    assert frame_stride >= DRAW * C and frame_stride + DRAW * C <= gap
    if big:
        assert PLAYER_STEP + DRAW * C <= frame_stride
        assert DRAW_BASE + 0x481740 + 2 * gap <= 0x06400000
    else:
        assert 2 * DRAW * C <= PLAYER_STEP, 'two frames of player 1 must end before player 2 starts'
    where = {a: CAVES_BIG + 0x100 * n for n, a in enumerate(OLD_CAVES)} if words > 3 else None
    src = section_lines(pnach, 'Onscreen Limit - Choose ONE\\128 Onscreen')
    assert len(src) == 293, len(src)
    slot = {0x80: C, 0x8E: C + 14, 0x92: C + 18, 0x93: C + 19, 0x7F: C - 1}
    out, changed = [], 0
    cave_words = large_masks(words, where) if large else mask_caves(words, mirror, where)
    allocation = mirror if large else words * mirror
    cave_range = [(a, a + 4 * 24) for a in OLD_CAVES]
    for place, address, kind, value in src:
        w = value
        op, rs, rt, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
        if any(lo <= address < hi for lo, hi in cave_range):
            continue  # regenerated below
        if op == 0x02 and where and ((w & 0x3FFFFFF) << 2) in where:   # j into a mask cave that moved
            w = j(where[(w & 0x3FFFFFF) << 2])
        elif op in (0x0A, 0x0B) and imm in slot:                   # slti / sltiu count
            w = (w & ~0xFFFF) | slot[imm]
        elif op in (0x0A, 0x0B) and imm == 0x100:                  # hit-list length
            w = (w & ~0xFFFF) | (2 * C)
        elif op == 0x09 and rs == 0 and imm in slot:               # li count
            w = (w & ~0xFFFF) | slot[imm]
        elif op == 0x09 and rs == 0 and imm == 0x201:              # list stride / 4
            w = (w & ~0xFFFF) | (4 * C + 1)
        elif op == 0x19 and rs == 0 and imm == 0x3F8:              # daddiu (C-1)*8
            w = (w & ~0xFFFF) | ((C - 1) * 8)
        elif op in (0x23, 0x2B) and imm == 0x800:                  # lw/sw list count field
            w = (w & ~0xFFFF) | (16 * C)
        elif op == 0x09 and imm == 0x804:                          # list stride
            w = (w & ~0xFFFF) | (16 * C + 4)
        elif op == 0x09 and imm == 0x2800:                         # list base low half
            w = (w & ~0xFFFF) | (LISTS & 0xFFFF)
        elif op == 0x09 and rs == 0 and imm == 0x3FE0:             # last render entry
            offset = (C + 18) * ENTRY
            if large:
                assert address == 0x116D00
                w = j(0x06068640)
                cave_words[0x06068640] = [lui(rt, offset >> 16), j(address + 8), ori(rt, rt, offset)]
            else:
                w = li16(rt, offset)
        elif op == 0x09 and imm == 0x3800:                         # C render entries (rewritten below when over 15 bits)
            w = (w & ~0xFFFF) | ((C * ENTRY) & 0xFFFF)
        elif op == 0x09 and rs == SP and imm in (0xFD40, 0x02C0):  # stack frame -0x2C0 / +0x2C0
            size = 0xC0 + 4 * C
            w = (w & ~0xFFFF) | ((-size if imm == 0xFD40 else size) & 0xFFFF)
        elif address in (0x114084, 0x14DD2C):                      # lui: last record offset
            w = (w & ~0xFFFF) | (((C + 18) * RECORD) >> 16)
        elif address in (0x114094, 0x14DD30):                      # ori
            w = (w & ~0xFFFF) | (((C + 18) * RECORD) & 0xFFFF)
        elif address in (0x115B54, 0x115B94):                      # lui: records + mask mirrors
            w = (w & ~0xFFFF) | (allocation >> 16)
        elif address in (0x115B5C, 0x115BA0):
            w = (w & ~0xFFFF) | (allocation & 0xFFFF)
        elif op == 0x0F and imm in (0x05B8, 0x05BB):              # draw buffers out of the heap
            w = (w & ~0xFFFF) | ((DRAW_BASE >> 16) if imm == 0x05B8 else ((DRAW_BASE + gap) >> 16))
        elif address == 0x1D3458:                                  # lui at,3: B = A + 0x30000
            assert w == 0x3C010003, hex(w)
            w = (w & ~0xFFFF) | (gap >> 16)
        elif address == 0x1D34F4:                                  # xori frame toggle (s6 = 0, then one frame)
            w = sll(22, 23, shift) if big else (w & ~0xFFFF) | frame_stride
        elif address in (0x1D283C, 0x1D2844, 0x1D284C, 0x1D2AA8, 0x1D2AAC, 0x1D2AB4):
            pass                                                    # frame multiply, rewritten below
        elif large and address == 0x302650:  # a0 already holds alignment 16 from 0x115B70
            w = lui(A1, (S * ENTRY) >> 16)
        elif address == 0x302658:
            w = ori(A1, A1, S * ENTRY) if large else li16(rt, S * ENTRY)
        elif address == 0x302668:                                  # qwords to clear
            w = (w & ~0xFFFF) | (S * ENTRY // 16)
        if w != value:
            changed += 1
        out.append((place, address, w))
    if C * ENTRY > 0x7FFF:
        # base + C entries, where one addiu no longer reaches: (address of `sll v1,zero,3`, target register).
        # Was: sll v1,zero,3; subu v1,v1,sX; sll v1,v1,4; addu v1,fp,v1; b ...; addiu target,v1,C*0x70
        # with sX zero, so v1 ends as fp. Now: ori v1,zero,C*0x70; nop; nop; addu target,fp,v1; b ...; move v1,fp.
        V1, FP = 3, 30
        far = {}
        for at, target in ((0x1D66D0, 22), (0x1D6888, 18)):
            far[at] = lui(V1, (C * ENTRY) >> 16)
            far[at + 4] = ori(V1, V1, C * ENTRY)
            far[at + 8] = NOP
            far[at + 12] = addu(target, FP, V1)
            far[at + 20] = addu(V1, FP, ZERO)
        out = [(pl, a, w) for pl, a, w in out if a not in far] + [(2, a, w) for a, w in far.items()]
        changed += len(far)
    # frame index * (0x140 * C): t2 = t2 * (C*0x140 >> 12) << 12, via shift-and-subtract
    k = frame_stride >> 12
    assert frame_stride == k << 12 and (big or k in (10, 15))
    if big:
        mul = {0x1D283C: sll(T1, T2, 0), 0x1D2844: addu(T2, T2, ZERO), 0x1D284C: sll(T2, T2, shift),
               0x1D2AA8: sll(A1, T1, 0), 0x1D2AAC: addu(A1, A1, ZERO), 0x1D2AB4: sll(A1, A1, shift)}
        out = [(p, a, mul.get(a, w)) for p, a, w in out]
        changed += 6
        # REVERSE_PLAYERS: the set-up loop at 0x1D3310 keeps the player's offset at 0xB0(sp): it now
        # starts at PLAYER_STEP and steps down, so player 1's packets are written last.
        reverse = {0x1D333C: j(REVERSE_CAVE),                        # was sw zero,0xA0(sp)
                   0x1D3340: 0xAFA000A0,                             # sw zero,0xA0(sp)   (was sw zero,0xB0(sp))
                   REVERSE_CAVE: lui(V0, PLAYER_STEP >> 16),
                   REVERSE_CAVE + 4: ori(V0, V0, PLAYER_STEP & 0xFFFF),
                   REVERSE_CAVE + 8: j(0x1D3344),
                   REVERSE_CAVE + 12: 0xAFA200B0,                    # sw v0,0xB0(sp)
                   0x1D3628: lui(A0, (-PLAYER_STEP >> 16) & 0xFFFF),  # was lui a0,1
                   0x1D362C: ori(A1, A0, -PLAYER_STEP & 0xFFFF)}     # was ori a1,a0,0x4810
        assert not any(a in reverse for _, a, _ in out)
        out += [(2, a, w) for a, w in reverse.items()]
        changed += len(reverse)
    if k == 15:
        mul = {0x1D283C: sll(T1, T2, 4), 0x1D2844: subu(T2, T1, T2), 0x1D284C: sll(T2, T2, 12),
               0x1D2AA8: sll(A1, T1, 4), 0x1D2AAC: subu(A1, A1, T1), 0x1D2AB4: sll(A1, A1, 12)}
        out = [(p, a, mul.get(a, w)) for p, a, w in out]
        changed += 6
    # hit lists: base lui 0x30 -> LISTS high half (the paired addiu low half set above)
    for a, reg in LIST_SITES.items():
        out.append((2, a, lui(reg, LISTS >> 16)))
    for at, code in cave_words.items():
        for n, w in enumerate(code):
            out.append((2, at + 4 * n, w))
    # sanity: no value of the old layout is left in a rewritten form
    return out, changed, S, words, mirror


def main():
    pnach, C, dst = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    patches, changed, S, words, mirror = generate(pnach, C)
    title = 'Onscreen Limit (generated)\\%d Onscreen' % C
    with open(dst, 'w', encoding='utf-8') as f:
        f.write('[%s]\n' % title)
        f.write('// Generated by dw3xl/make_onscreen.py from the 128 Onscreen section: %d people slots, %d total, '
                '%d mask words, mirror stride 0x%X, hit lists at 0x%08X.\n' % (C, S, words, mirror, LISTS))
        for place, address, w in patches:
            f.write('patch=%d,EE,2%07X,extended,%08X\n' % (place, address, w))
    print('%s: %d patches (%d rewritten), %d slots, %d mask words' % (title, len(patches), changed, S, words))


if __name__ == '__main__':
    main()
