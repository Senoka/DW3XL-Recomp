#include "ps2/vu_ops.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// The unit being translated and its code address mask (VU1: 16 KB, VU0: 4 KB).
int g_unit = 1;
std::uint32_t kMask = 16383u;
constexpr int kAcc = 32;

struct Program {
    std::uint64_t key;
    std::uint32_t entry;
    std::vector<std::uint8_t> code;
    bool met = false;   // recorded in play: translated for speed too
};

std::uint32_t word(const std::vector<std::uint8_t> &code, std::uint32_t at) {
    std::uint32_t v;
    std::memcpy(&v, code.data() + (at & kMask), 4);
    return v;
}

std::string label(std::uint32_t pc) { return std::format("L_{:04X}", pc); }

const char *const kLane = "xyzw";

bool lane(unsigned dest, int i) { return dest & (8u >> i); }

struct Upper {
    std::string pre, post;
    bool sets_flags = false;
    int target = -1;
    unsigned mask = 0;
    bool normalized = false;
    std::vector<int> shadow_reads;
};

std::string vf(unsigned i, int lane_index) {
    if (!i) return lane_index == 3 ? "0x3F800000u" : "0u";
    return std::format("r.vf[{}].w[{}]", i, lane_index);
}

std::string vreg(unsigned i) { return i ? std::format("vload(r.vf[{}])", i) : "v4u{0u, 0u, 0u, 0x3F800000u}"; }

std::string shadow(int reg) { return reg == kAcc ? "nacc" : std::format("n{}", reg); }
std::string raw(int reg) { return reg == kAcc ? "r.acc" : std::format("r.vf[{}]", reg); }

std::string lane_mask(unsigned d) {
    std::string mask = "v4u{";
    for (int i = 0; i < 4; ++i) mask += std::string(i ? ", " : "") + (lane(d, i) ? "0xFFFFFFFFu" : "0u");
    return mask + "}";
}

Upper upper(std::uint32_t hi, bool flags_live) {
    Upper u;
    const unsigned dest = (hi >> 21) & 15u, ft = (hi >> 16) & 31u, fs = (hi >> 11) & 31u, fd = (hi >> 6) & 31u, bc = hi & 3u;
    const unsigned funct = hi & 63u;
    enum Kind { Nop, Add, Sub, Madd, Msub, Max, Min, Mul, Abs, Ftoi, Itof, Clip, Opmula, Opmsub } kind = Nop;
    enum Src { Vec, Bc, Q, I } src = Vec;
    int target = -1;
    bool flags = false;
    int frac = 0;
    static const int kFrac[4] = {0, 4, 12, 15};
    const auto set = [&](Kind k, Src s, int t, bool f) {
        kind = k;
        src = s;
        target = t;
        flags = f;
    };
    if (funct < 0x3C) {
        switch (funct) {
        case 0x00: case 0x01: case 0x02: case 0x03: set(Add, Bc, fd, true); break;
        case 0x04: case 0x05: case 0x06: case 0x07: set(Sub, Bc, fd, true); break;
        case 0x08: case 0x09: case 0x0A: case 0x0B: set(Madd, Bc, fd, true); break;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: set(Msub, Bc, fd, true); break;
        case 0x10: case 0x11: case 0x12: case 0x13: set(Max, Bc, fd, false); break;
        case 0x14: case 0x15: case 0x16: case 0x17: set(Min, Bc, fd, false); break;
        case 0x18: case 0x19: case 0x1A: case 0x1B: set(Mul, Bc, fd, true); break;
        case 0x1C: set(Mul, Q, fd, true); break;
        case 0x1D: set(Max, I, fd, false); break;
        case 0x1E: set(Mul, I, fd, true); break;
        case 0x1F: set(Min, I, fd, false); break;
        case 0x20: set(Add, Q, fd, true); break;
        case 0x21: set(Madd, Q, fd, true); break;
        case 0x22: set(Add, I, fd, true); break;
        case 0x23: set(Madd, I, fd, true); break;
        case 0x24: set(Sub, Q, fd, true); break;
        case 0x25: set(Msub, Q, fd, true); break;
        case 0x26: set(Sub, I, fd, true); break;
        case 0x27: set(Msub, I, fd, true); break;
        case 0x28: set(Add, Vec, fd, true); break;
        case 0x29: set(Madd, Vec, fd, true); break;
        case 0x2A: set(Mul, Vec, fd, true); break;
        case 0x2B: set(Max, Vec, fd, false); break;
        case 0x2C: set(Sub, Vec, fd, true); break;
        case 0x2D: set(Msub, Vec, fd, true); break;
        case 0x2E: set(Opmsub, Vec, fd, true); break;
        case 0x2F: set(Min, Vec, fd, false); break;
        default: break;
        }
    } else {
        const unsigned index = ((hi >> 6) & 31u) * 4u + (funct & 3u);
        switch (index) {
        case 0x00: case 0x01: case 0x02: case 0x03: set(Add, Bc, kAcc, true); break;
        case 0x04: case 0x05: case 0x06: case 0x07: set(Sub, Bc, kAcc, true); break;
        case 0x08: case 0x09: case 0x0A: case 0x0B: set(Madd, Bc, kAcc, true); break;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: set(Msub, Bc, kAcc, true); break;
        case 0x10: case 0x11: case 0x12: case 0x13: set(Itof, Vec, static_cast<int>(ft), false); frac = kFrac[index & 3u]; break;
        case 0x14: case 0x15: case 0x16: case 0x17: set(Ftoi, Vec, static_cast<int>(ft), false); frac = kFrac[index & 3u]; break;
        case 0x18: case 0x19: case 0x1A: case 0x1B: set(Mul, Bc, kAcc, true); break;
        case 0x1C: set(Mul, Q, kAcc, true); break;
        case 0x1D: set(Abs, Vec, static_cast<int>(ft), false); break;
        case 0x1E: set(Mul, I, kAcc, true); break;
        case 0x1F: set(Clip, Vec, -1, false); break;
        case 0x20: set(Add, Q, kAcc, true); break;
        case 0x21: set(Madd, Q, kAcc, true); break;
        case 0x22: set(Add, I, kAcc, true); break;
        case 0x23: set(Madd, I, kAcc, true); break;
        case 0x24: set(Sub, Q, kAcc, true); break;
        case 0x25: set(Msub, Q, kAcc, true); break;
        case 0x26: set(Sub, I, kAcc, true); break;
        case 0x27: set(Msub, I, kAcc, true); break;
        case 0x28: set(Add, Vec, kAcc, true); break;
        case 0x29: set(Madd, Vec, kAcc, true); break;
        case 0x2A: set(Mul, Vec, kAcc, true); break;
        case 0x2C: set(Sub, Vec, kAcc, true); break;
        case 0x2D: set(Msub, Vec, kAcc, true); break;
        case 0x2E: set(Opmula, Vec, kAcc, true); break;
        default: break;
        }
    }
    if (kind == Nop) return u;
    if (kind == Clip) {
        u.pre = std::format("const std::uint32_t uclip = clip_value(r, r.vf[{}], r.vf[{}].w[3]); ", fs, ft);
        u.post = "r.clip = uclip; fl.set_clip(uclip, fl.now()); ";
        return u;
    }
    unsigned d = dest;
    if (kind == Opmula || kind == Opmsub) d = 0xE;
    if (d == 0 || (target == 0 && !(flags && flags_live))) return u;
    const auto b = [&](int i) -> std::string {
        switch (src) {
        case Vec: return vf(ft, i);
        case Bc: return vf(ft, static_cast<int>(bc));
        case Q: return "r.q";
        default: return "r.i";
        }
    };
    const std::string dst = target == kAcc ? "r.acc" : std::format("r.vf[{}]", target);
    const bool vector = kind == Add || kind == Sub || kind == Mul || kind == Madd || kind == Msub || kind == Max || kind == Min || kind == Abs || kind == Ftoi || kind == Itof;
    const bool arithmetic = kind == Add || kind == Sub || kind == Mul || kind == Madd || kind == Msub;
    if (target != 0) {
        u.target = target;
        u.mask = d;
        u.normalized = vector && arithmetic;
    }
    if (arithmetic) {
        const auto operand = [&](unsigned reg) -> std::string {
            if (!reg) return vreg(0);
            u.shadow_reads.push_back(static_cast<int>(reg));
            return shadow(static_cast<int>(reg));
        };
        std::string nb;
        switch (src) {
        case Vec: nb = operand(ft); break;
        case Bc:
            if (ft) u.shadow_reads.push_back(static_cast<int>(ft));
            nb = ft ? std::format("vsplat(n{}[{}])", ft, bc) : std::format("vsplat({})", vf(0, static_cast<int>(bc)));
            break;
        case Q: nb = "vfix(vsplat(r.q))"; break;
        default: nb = "vfix(vsplat(r.i))"; break;
        }
        const std::string ns = operand(fs);
        if (kind == Madd || kind == Msub) u.shadow_reads.push_back(kAcc);
        switch (kind) {
        case Add: u.pre += std::format("const v4u uv = vaddn({}, {}); ", ns, nb); break;
        case Sub: u.pre += std::format("const v4u uv = vsubn({}, {}); ", ns, nb); break;
        case Mul: u.pre += std::format("const v4u uv = vmuln({}, {}); ", ns, nb); break;
        case Madd: u.pre += std::format("const v4u uv = vmaddn(nacc, {}, {}); ", ns, nb); break;
        default: u.pre += std::format("const v4u uv = vmsubn(nacc, {}, {}); ", ns, nb); break;
        }
    }
    if (vector) {
        std::string vb;
        switch (src) {
        case Vec: vb = vreg(ft); break;
        case Bc: vb = std::format("vsplat({})", vf(ft, static_cast<int>(bc))); break;
        case Q: vb = "vsplat(r.q)"; break;
        default: vb = "vsplat(r.i)"; break;
        }
        const std::string vs = vreg(fs);
        std::string e;
        switch (kind) {
        case Max: e = std::format("vmax({}, {})", vs, vb); break;
        case Min: e = std::format("vmin({}, {})", vs, vb); break;
        case Abs: e = std::format("vabs({})", vs); break;
        case Ftoi: e = std::format("vftoi({}, {})", vs, frac); break;
        case Itof: e = std::format("vitof({}, {})", vs, frac); break;
        default: break;
        }
        if (!e.empty()) u.pre += std::format("const v4u uv = {}; ", e);
        if (target == 0) {
            u.post = std::format("{{ Reg128 uf; vstore(uf, uv); flags(r, uf, {}u); fl.set_mac(r.mac, r.status); }} ", d);
            u.sets_flags = true;
            return u;
        }
        if (d == 0xF) u.post += std::format("vstore({}, uv); ", dst);
        else u.post += std::format("vstore({0}, vsel(vload({0}), uv, {1})); ", dst, lane_mask(d));
        u.sets_flags = flags;
        if (flags && flags_live) u.post += std::format("flags(r, {}, {}u); fl.set_mac(r.mac, r.status); ", dst, d);
        return u;
    }
    for (int i = 0; i < 4; ++i) {
        if (!lane(d, i)) continue;
        std::string e;
        switch (kind) {
        case Add: e = std::format("add({}, {})", vf(fs, i), b(i)); break;
        case Sub: e = std::format("sub({}, {})", vf(fs, i), b(i)); break;
        case Mul: e = std::format("mul({}, {})", vf(fs, i), b(i)); break;
        case Madd: e = std::format("madd(r.acc.w[{}], {}, {})", i, vf(fs, i), b(i)); break;
        case Msub: e = std::format("msub(r.acc.w[{}], {}, {})", i, vf(fs, i), b(i)); break;
        case Max: e = std::format("max({}, {})", vf(fs, i), b(i)); break;
        case Min: e = std::format("min({}, {})", vf(fs, i), b(i)); break;
        case Abs: e = std::format("({} & 0x7FFFFFFFu)", vf(fs, i)); break;
        case Ftoi: e = std::format("fp::to_fixed({}, {})", vf(fs, i), frac); break;
        case Itof: e = std::format("fp::from_fixed(r.vf[{}].sw[{}], {})", fs, i, frac); break;
        case Opmula: {
            static const int a[3] = {1, 2, 0}, c[3] = {2, 0, 1};
            e = std::format("mul({}, {})", vf(fs, a[i]), vf(ft, c[i]));
            break;
        }
        case Opmsub: {
            static const int a[3] = {1, 2, 0}, c[3] = {2, 0, 1};
            e = std::format("msub(r.acc.w[{}], {}, {})", i, vf(fs, a[i]), vf(ft, c[i]));
            break;
        }
        default: break;
        }
        u.pre += std::format("const std::uint32_t u{} = {}; ", kLane[i], e);
    }
    if (target == 0) {
        u.post = "{ Reg128 uf{}; ";
        for (int i = 0; i < 4; ++i)
            if (lane(d, i)) u.post += std::format("uf.w[{}] = u{}; ", i, kLane[i]);
        u.post += std::format("flags(r, uf, {}u); fl.set_mac(r.mac, r.status); }} ", d);
        u.sets_flags = true;
        return u;
    }
    for (int i = 0; i < 4; ++i)
        if (lane(d, i)) u.post += std::format("{}.w[{}] = u{}; ", dst, i, kLane[i]);
    u.sets_flags = flags;
    if (flags && flags_live) u.post += std::format("flags(r, {}, {}u); fl.set_mac(r.mac, r.status); ", dst, d);
    return u;
}

std::string lanes_copy(unsigned dest, const std::string &to, const std::string &from_qword) {
    if (dest == 0xF) return std::format("std::memcpy(&{}, {}, 16); ", to, from_qword);
    std::string s;
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) s += std::format("std::memcpy(&{}.w[{}], {} + {}, 4); ", to, i, from_qword, i * 4);
    return s;
}

std::string lanes_store(unsigned dest, const std::string &qword_expr, const std::string &from) {
    if (dest == 0xF) return std::format("std::memcpy({}, &{}, 16); ", qword_expr, from);
    std::string s;
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) s += std::format("std::memcpy({} + {}, &{}.w[{}], 4); ", qword_expr, i * 4, from, i);
    return s;
}

struct Lower {
    std::string code;
    // Runs after the upper instruction of the pair has committed its flags (FSSET)
    std::string after_upper;
    int writes = -1;
    bool reads_flags = false, reads_status = false;
    bool branch = false, jump = false;
    std::uint32_t target = 0;
    bool supported = true;
};

Lower lower(std::uint32_t w, std::uint32_t pc) {
    Lower l;
    const unsigned dest = (w >> 21) & 15u, it = (w >> 16) & 15u, is = (w >> 11) & 15u, id = (w >> 6) & 15u;
    const unsigned ft = (w >> 16) & 31u, fs = (w >> 11) & 31u;
    const std::int32_t imm11 = static_cast<std::int32_t>(w << 21) >> 21;
    std::string &c = l.code;
    if ((w >> 25) == 0x40u) {
        const unsigned funct = w & 63u;
        if (funct < 0x3C) {
            switch (funct) {
            case 0x30: c = std::format("set_vi(r, {}, r.vi[{}] + r.vi[{}]); ", id, is, it); break;
            case 0x31: c = std::format("set_vi(r, {}, r.vi[{}] - r.vi[{}]); ", id, is, it); break;
            case 0x32: c = std::format("set_vi(r, {}, r.vi[{}] + {}u); ", it, is, static_cast<std::uint32_t>(static_cast<std::int32_t>(((w >> 6) & 31u) << 27) >> 27)); break;
            case 0x34: c = std::format("set_vi(r, {}, r.vi[{}] & r.vi[{}]); ", id, is, it); break;
            case 0x35: c = std::format("set_vi(r, {}, r.vi[{}] | r.vi[{}]); ", id, is, it); break;
            default: l.supported = false; break;
            }
            return l;
        }
        const unsigned index = ((w >> 6) & 31u) * 4u + (funct & 3u);
        const unsigned fsf = (w >> 21) & 3u, ftf = (w >> 23) & 3u;
        switch (index) {
        case 0x30:
            if (ft) l.writes = static_cast<int>(ft);
            if (ft) for (int i = 0; i < 4; ++i) if (lane(dest, i)) c += std::format("r.vf[{}].w[{}] = r.vf[{}].w[{}]; ", ft, i, fs, i);
            break;
        case 0x31:
            if (ft) l.writes = static_cast<int>(ft);
            if (ft) {
                c = std::format("{{ const Reg128 m = r.vf[{}]; ", fs);
                for (int i = 0; i < 4; ++i) if (lane(dest, i)) c += std::format("r.vf[{}].w[{}] = m.w[{}]; ", ft, i, (i + 1) & 3);
                c += "} ";
            }
            break;
        case 0x34:
            if (ft) l.writes = static_cast<int>(ft);
            c = std::format("{{ const std::uint8_t *q = qword(mem, r.vi[{}]); ", is);
            if (ft) c += lanes_copy(dest, std::format("r.vf[{}]", ft), "q");
            c += std::format("set_vi(r, {}, r.vi[{}] + 1u); }} ", is, is);
            break;
        case 0x35:
            c = std::format("{{ std::uint8_t *q = qword(mem, r.vi[{}]); ", it) + lanes_store(dest, "q", std::format("r.vf[{}]", fs)) +
                std::format("set_vi(r, {}, r.vi[{}] + 1u); }} ", it, it);
            break;
        case 0x36:
            if (ft) l.writes = static_cast<int>(ft);
            c = std::format("{{ set_vi(r, {}, r.vi[{}] - 1u); const std::uint8_t *q = qword(mem, r.vi[{}]); ", is, is, is);
            if (ft) c += lanes_copy(dest, std::format("r.vf[{}]", ft), "q");
            c += "} ";
            break;
        case 0x37:
            c = std::format("{{ set_vi(r, {}, r.vi[{}] - 1u); std::uint8_t *q = qword(mem, r.vi[{}]); ", it, it, it) +
                lanes_store(dest, "q", std::format("r.vf[{}]", fs)) + "} ";
            break;
        case 0x38: c = std::format("{{ const std::uint32_t qb = fl.begin_q(r); vu::div(r, r.vf[{}].w[{}], r.vf[{}].w[{}]); fl.end_q(r, qb, 7u); }} ", fs, fsf, ft, ftf); break;
        case 0x39: c = std::format("{{ const std::uint32_t qb = fl.begin_q(r); vu::sqrt(r, r.vf[{}].w[{}]); fl.end_q(r, qb, 7u); }} ", ft, ftf); break;
        case 0x3A: c = std::format("{{ const std::uint32_t qb = fl.begin_q(r); vu::rsqrt(r, r.vf[{}].w[{}], r.vf[{}].w[{}]); fl.end_q(r, qb, 13u); }} ", fs, fsf, ft, ftf); break;
        case 0x3B: c = "fl.flush_q(r); "; break;
        case 0x3C: c = std::format("set_vi(r, {}, r.vf[{}].w[{}]); ", it, fs, fsf); break;
        case 0x3D:
            if (ft) l.writes = static_cast<int>(ft);
            if (ft) {
                c = std::format("{{ const std::uint32_t v = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(r.vi[{}]))); ", is);
                for (int i = 0; i < 4; ++i) if (lane(dest, i)) c += std::format("r.vf[{}].w[{}] = v; ", ft, i);
                c += "} ";
            }
            break;
        case 0x3E:
            for (int i = 0; i < 4; ++i)
                if (lane(dest, i)) {
                    c = std::format("{{ std::uint16_t v; std::memcpy(&v, qword(mem, r.vi[{}]) + {}, 2); set_vi(r, {}, v); }} ", is, i * 4, it);
                    break;
                }
            break;
        case 0x3F:
            c = std::format("{{ std::uint8_t *q = qword(mem, r.vi[{}]); const std::uint32_t v = r.vi[{}]; ", is, it);
            for (int i = 0; i < 4; ++i) if (lane(dest, i)) c += std::format("std::memcpy(q + {}, &v, 4); ", i * 4);
            c += "} ";
            break;
        case 0x40:
            if (ft) l.writes = static_cast<int>(ft);
            c = "r.r = vu::rand_next(r.r); ";
            if (ft) for (int i = 0; i < 4; ++i) if (lane(dest, i)) c += std::format("r.vf[{}].w[{}] = r.r | fp::kOne; ", ft, i);
            break;
        case 0x41:
            if (ft) l.writes = static_cast<int>(ft);
            if (ft) for (int i = 0; i < 4; ++i) if (lane(dest, i)) c += std::format("r.vf[{}].w[{}] = (r.r & 0x7FFFFFu) | fp::kOne; ", ft, i);
            break;
        case 0x42: c = std::format("r.r = r.vf[{}].w[{}] & 0x7FFFFFu; ", fs, fsf); break;
        case 0x43: c = std::format("r.r = (r.r ^ r.vf[{}].w[{}]) & 0x7FFFFFu; ", fs, fsf); break;
        case 0x64:
            if (ft) l.writes = static_cast<int>(ft);
            if (ft) for (int i = 0; i < 4; ++i) if (lane(dest, i)) c += std::format("r.vf[{}].w[{}] = r.p; ", ft, i); break;
        case 0x68: c = std::format("set_vi(r, {}, vu::top(1)); ", it); break;
        case 0x69: c = std::format("set_vi(r, {}, vu::itop(1)); ", it); break;
        case 0x6C: c = std::format("vu::kick(1, r.vi[{}]); ", is); break;
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x78: case 0x79: case 0x7A: case 0x7C: case 0x7D: case 0x7E:
            c = std::format("efu(r, {}u, {}u, {}u); ", index, fs, fsf);
            break;
        case 0x7B: break;
        default: l.supported = false; break;
        }
        return l;
    }
    const std::uint32_t imm15 = ((w >> 10) & 0x7800u) | (w & 0x7FFu);
    const std::uint32_t imm12 = ((w >> 10) & 0x800u) | (w & 0x7FFu);
    const std::uint32_t target = (pc + 8u + static_cast<std::uint32_t>(imm11) * 8u) & kMask;
    switch (w >> 25) {
    case 0x00:
        if (ft) l.writes = static_cast<int>(ft);
        c = std::format("{{ const std::uint8_t *q = qword(mem, r.vi[{}] + {}u); ", is, static_cast<std::uint32_t>(imm11));
        if (ft) c += lanes_copy(dest, std::format("r.vf[{}]", ft), "q");
        c += "} ";
        break;
    case 0x01:
        c = std::format("{{ std::uint8_t *q = qword(mem, r.vi[{}] + {}u); ", it, static_cast<std::uint32_t>(imm11)) + lanes_store(dest, "q", std::format("r.vf[{}]", fs)) + "} ";
        break;
    case 0x04:
        for (int i = 0; i < 4; ++i)
            if (lane(dest, i)) {
                c = std::format("{{ std::uint16_t v; std::memcpy(&v, qword(mem, r.vi[{}] + {}u) + {}, 2); set_vi(r, {}, v); }} ", is, static_cast<std::uint32_t>(imm11), i * 4, it);
                break;
            }
        break;
    case 0x05:
        c = std::format("{{ std::uint8_t *q = qword(mem, r.vi[{}] + {}u); const std::uint32_t v = r.vi[{}]; ", is, static_cast<std::uint32_t>(imm11), it);
        for (int i = 0; i < 4; ++i) if (lane(dest, i)) c += std::format("std::memcpy(q + {}, &v, 4); ", i * 4);
        c += "} ";
        break;
    case 0x08: c = std::format("set_vi(r, {}, r.vi[{}] + {}u); ", it, is, imm15); break;
    case 0x09: c = std::format("set_vi(r, {}, r.vi[{}] - {}u); ", it, is, imm15); break;
    case 0x10: c = std::format("set_vi(r, 1, (fl.clip() & 0xFFFFFFu) == {}u ? 1u : 0u); ", w & 0xFFFFFFu); break;
    case 0x11: c = std::format("r.clip = {}u; fl.set_clip(r.clip, fl.now() - 4u); ", w & 0xFFFFFFu); break;
    case 0x12: c = std::format("set_vi(r, 1, (fl.clip() & {}u) ? 1u : 0u); ", w & 0xFFFFFFu); break;
    case 0x13: c = std::format("set_vi(r, 1, ((fl.clip() | {}u) & 0xFFFFFFu) == 0xFFFFFFu ? 1u : 0u); ", w & 0xFFFFFFu); break;
    case 0x14: c = std::format("set_vi(r, {}, (fl.status() & 0xFFFu) == {}u ? 1u : 0u); ", it, imm12); l.reads_flags = l.reads_status = true; break;
    case 0x15: l.after_upper = std::format("r.status = (r.status & 0x3Fu) | {}u; fl.force_mac(r.mac, r.status); ", imm12 & 0xFC0u); l.reads_flags = l.reads_status = true; break;
    case 0x16: c = std::format("set_vi(r, {}, fl.status() & {}u); ", it, imm12); l.reads_flags = l.reads_status = true; break;
    case 0x17: c = std::format("set_vi(r, {}, (fl.status() & 0xFFFu) | {}u); ", it, imm12); l.reads_flags = l.reads_status = true; break;
    case 0x18: c = std::format("set_vi(r, {}, (fl.mac() & 0xFFFFu) == r.vi[{}] ? 1u : 0u); ", it, is); l.reads_flags = true; break;
    case 0x1A: c = std::format("set_vi(r, {}, fl.mac() & r.vi[{}]); ", it, is); l.reads_flags = true; break;
    case 0x1B: c = std::format("set_vi(r, {}, (fl.mac() & 0xFFFFu) | r.vi[{}]); ", it, is); l.reads_flags = true; break;
    case 0x1C: c = std::format("set_vi(r, {}, fl.clip() & 0xFFFu); ", it); break;
    case 0x20: c = "pend = true; "; l.branch = true; l.target = target; break;
    case 0x21: c = std::format("set_vi(r, {}, {}u); pend = true; ", it, (pc + 16u) / 8u); l.branch = true; l.target = target; break;
    case 0x24: c = std::format("jpc = (static_cast<std::uint32_t>(r.vi[{}]) * 8u) & {}u; pendj = true; ", is, kMask); l.jump = true; break;
    case 0x25: c = std::format("jpc = (static_cast<std::uint32_t>(r.vi[{}]) * 8u) & {}u; set_vi(r, {}, {}u); pendj = true; ", is, kMask, it, (pc + 16u) / 8u); l.jump = true; break;
    case 0x28: c = std::format("pend = r.vi[{}] == r.vi[{}]; ", is, it); l.branch = true; l.target = target; break;
    case 0x29: c = std::format("pend = r.vi[{}] != r.vi[{}]; ", is, it); l.branch = true; l.target = target; break;
    case 0x2C: c = std::format("pend = static_cast<std::int16_t>(r.vi[{}]) < 0; ", is); l.branch = true; l.target = target; break;
    case 0x2D: c = std::format("pend = static_cast<std::int16_t>(r.vi[{}]) > 0; ", is); l.branch = true; l.target = target; break;
    case 0x2E: c = std::format("pend = static_cast<std::int16_t>(r.vi[{}]) <= 0; ", is); l.branch = true; l.target = target; break;
    case 0x2F: c = std::format("pend = static_cast<std::int16_t>(r.vi[{}]) >= 0; ", is); l.branch = true; l.target = target; break;
    default: l.supported = false; break;
    }
    return l;
}

bool upper_sets_flags(std::uint32_t hi) { return upper(hi, true).sets_flags; }

void replace_all(std::string &s, const std::string &from, const std::string &to) {
    for (std::size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) s.replace(at, from.size(), to);
}

std::string local_vi(std::string o) {
    std::string declare, sync;
    replace_all(o, "set_vi(r, 0, ", "drop_vi(");
    replace_all(o, "r.vi[0]", "0u");
    for (int n = 1; n < 16; ++n) {
        const std::string set = std::format("set_vi(r, {}, ", n), get = std::format("r.vi[{}]", n);
        const bool written = o.find(set) != std::string::npos;
        if (!written && o.find(get) == std::string::npos) continue;
        replace_all(o, set, std::format("set_vi(i{}, ", n));
        replace_all(o, get, std::format("i{}", n));
        declare += std::format("    std::uint16_t i{} = r.vi[{}];\n", n, n);
        if (written) sync += std::format("r.vi[{}] = i{}; ", n, n);
    }
    const std::size_t body = o.find("    goto L_");
    o.insert(body, declare);
    if (!sync.empty()) {
        replace_all(o, "vu::interpret(", sync + "vu::interpret(");
        replace_all(o, "r.tpc = ", sync + "r.tpc = ");
    }
    return o;
}

// Keeps the float registers and ACC a program touches in locals instead of the Vu0Regs in memory:
// every upper op used to store its result to r.vf/r.acc as well as updating its shadow, and some
// ops read operands back from memory. They are written back where anything outside the program
// can look at them: before falling back to the interpreter, at the end (r.tpc), and before efu()
// (which reads r.vf itself). vf0 is constant and stays as is.
std::string local_vf(std::string o) {
    std::string declare, sync;
    const auto use = [&](const std::string &reg, const std::string &local) {
        if (o.find(reg) == std::string::npos) return;
        replace_all(o, reg, local);
        declare += std::format("    Reg128 {} = {};\n", local, reg);
        sync += std::format("{} = {}; ", reg, local);
    };
    for (int n = 1; n < 32; ++n) use(std::format("r.vf[{}]", n), std::format("f{}", n));
    use("r.acc", "facc");
    if (declare.empty()) return o;
    const std::string anchor = o.find("    fl.start(r);\n") != std::string::npos ? "    fl.start(r);\n" : "    (void)fl;\n";
    o.insert(o.find(anchor) + anchor.size(), declare);
    replace_all(o, "vu::interpret(", sync + "vu::interpret(");
    replace_all(o, "r.tpc = ", sync + "r.tpc = ");
    replace_all(o, "efu(r, ", sync + "efu(r, ");
    return o;
}

// The integer register a lower instruction's code writes, or -1.
int vi_written(const std::string &code) {
    const std::size_t at = code.find("set_vi(r, ");
    if (at == std::string::npos) return -1;
    return std::atoi(code.c_str() + at + 10);
}

bool g_vu0_flags_unread = false;

std::string generate(const Program &p, std::string &name) {
    const std::vector<std::uint32_t> pcs = ps2::vu::reachable(p.code.data(), kMask, p.entry);
    std::set<std::uint32_t> in(pcs.begin(), pcs.end());
    std::map<std::uint32_t, Lower> lowers;
    bool any_status = false, any_flags = false, any_q = false, any_clip = false;
    for (std::uint32_t pc : pcs) {
        const std::uint32_t lo = word(p.code, pc), hi = word(p.code, pc + 4);
        Lower l;
        if (!(hi & 0x80000000u)) l = lower(lo, pc);
        if (ps2::vu::branch_in_delay_slot(p.code.data(), kMask, pc)) l.supported = false;
        for (const std::uint32_t latency : {7u, 13u})
            replace_all(l.code, std::format("fl.end_q(r, qb, {}u)", latency), std::format("fl.end_q(r, qb, {}u)", ps2::vu::q_delay(p.code.data(), kMask, pc, latency)));
        any_status = any_status || l.reads_status;
        any_flags = any_flags || l.reads_flags;
        any_q = any_q || l.code.find("fl.end_q(") != std::string::npos;
        any_clip = any_clip || ps2::vu::reads_clip(lo, hi);
        lowers[pc] = l;
    }
    // The EE can read VU0's status and MAC flags after a VCALLMS (CFC2), sticky bits included, so a
    // VU0 program keeps them for every instruction, as the interpreter does.
    // With PS2_VU0_FLAGS_UNREAD=1 (a game whose own code reads the status flags only after clearing
    // them, and never the MAC flags: eerecomp checks that) only what the program reads itself counts,
    // unless any recorded program reads flags at all (one may run on into another).
    if (g_unit == 0 && !g_vu0_flags_unread) any_status = any_flags = true;
    std::map<std::uint32_t, bool> live_in;
    const auto successors = [&](std::uint32_t pc) {
        std::vector<std::int64_t> s{static_cast<std::int64_t>((pc + 8u) & kMask)};
        const std::uint32_t prev = (pc - 8u) & kMask;
        if (in.count(prev)) {
            const Lower &pl = lowers[prev];
            const std::uint32_t phi = word(p.code, prev + 4);
            if (pl.branch) s.push_back(pl.target);
            if (pl.jump || (phi & 0x40000000u)) s.push_back(-1);
        }
        return s;
    };
    for (std::uint32_t pc : pcs) live_in[pc] = false;
    for (bool changed = true; changed;) {
        changed = false;
        for (auto it = pcs.rbegin(); it != pcs.rend(); ++it) {
            const std::uint32_t pc = *it;
            bool out = false;
            for (std::int64_t s : successors(pc)) out = out || s < 0 || !in.count(static_cast<std::uint32_t>(s)) || live_in[static_cast<std::uint32_t>(s)];
            const std::uint32_t hi = word(p.code, pc + 4);
            bool reader_near = false;
            for (std::uint32_t k = 1; k <= 3; ++k) {
                const std::uint32_t q = (pc + 8u * k) & kMask;
                if (in.count(q) && (lowers[q].reads_flags || lowers[q].branch || lowers[q].jump)) reader_near = true;
            }
            const bool kills = upper_sets_flags(hi) && !reader_near;
            const bool v = lowers[pc].reads_flags || (!kills && out);
            if (v != live_in[pc]) {
                live_in[pc] = v;
                changed = true;
            }
        }
    }
    std::map<std::uint32_t, int> def;
    std::map<std::uint32_t, std::vector<std::uint32_t>> preds;
    std::set<std::uint32_t> targets;
    for (std::uint32_t pc : pcs) {
        const std::uint32_t lo = word(p.code, pc), hi = word(p.code, pc + 4);
        def[pc] = (hi & 0x80000000u) || ps2::vu::branch_delay_exempt(lo) ? -1 : vi_written(lowers[pc].code);
        if (lowers[pc].branch) targets.insert(lowers[pc].target & kMask);
        for (std::int64_t s : successors(pc))
            if (s >= 0 && in.count(static_cast<std::uint32_t>(s))) preds[static_cast<std::uint32_t>(s)].push_back(pc);
    }
    std::map<std::uint32_t, int> delay;
    std::set<std::uint32_t> keep_bk, set_bi;
    for (std::uint32_t pc : pcs) {
        if (!lowers[pc].branch) continue;
        const std::uint32_t lo = word(p.code, pc), op = lo >> 25, it = (lo >> 16) & 15u, is = (lo >> 11) & 15u;
        std::uint32_t reads = 0;
        if (op == 0x28 || op == 0x29) reads = (1u << is) | (1u << it);
        else if (op >= 0x2C && op <= 0x2F) reads = 1u << is;
        reads &= ~1u;
        bool hit = false;
        for (std::uint32_t q : preds[pc]) hit = hit || (def[q] > 0 && ((reads >> def[q]) & 1u));
        if (!hit) continue;
        const bool dynamic = pc == (p.entry & kMask) || targets.count(pc) || !in.count((pc - 8u) & kMask);
        delay[pc] = dynamic ? 2 : 1;
        for (std::uint32_t q : preds[pc]) {
            if (def[q] > 0) keep_bk.insert(q);
            if (dynamic) set_bi.insert(q);
        }
    }
    std::set<int> shadowed;
    for (std::uint32_t pc : pcs)
        for (int reg : upper(word(p.code, pc + 4), true).shadow_reads) shadowed.insert(reg);
    name = std::format("vu{}_{:016X}", g_unit, p.key);
    std::string o = std::format("void {}(Vu0Regs &r, std::uint8_t *mem) {{\n    FlagPipe fl;\n{}    bool pend = false, pendj = false, ending = false;\n    std::uint32_t jpc = 0;\n    (void)pend;\n    (void)pendj;\n    (void)ending;\n    (void)jpc;\n",
                                name, any_status || any_flags || any_clip ? "    fl.start(r);\n" : "    (void)fl;\n");
    if (!delay.empty()) o += "    std::uint16_t bk = 0, next_bk = 0;\n    unsigned bi = 0;\n    (void)bk;\n    (void)next_bk;\n    (void)bi;\n";
    for (int reg : shadowed) o += std::format("    v4u {} = vfix(vload({}));\n", shadow(reg), raw(reg));
    o += std::format("    goto {};\n", label(p.entry & kMask));
    for (std::uint32_t pc : pcs) {
        const std::uint32_t lo = word(p.code, pc), hi = word(p.code, pc + 4);
        bool out_live = false;
        for (std::int64_t s : successors(pc)) out_live = out_live || s < 0 || !in.count(static_cast<std::uint32_t>(s)) || live_in[static_cast<std::uint32_t>(s)];
        const Upper u = upper(hi, any_status ? true : (any_flags && out_live));
        const Lower &l = lowers[pc];
        std::string body;
        if (keep_bk.count(pc)) body += std::format("next_bk = r.vi[{}]; ", def[pc]);
        body += u.pre;
        std::string lcode = l.code;
        if (const auto d = delay.find(pc); d != delay.end()) {
            for (int reg = 1; reg < 16; ++reg) {
                if (d->second == 2) replace_all(lcode, std::format("r.vi[{}]", reg), std::format("(bi == {} ? bk : r.vi[{}])", reg, reg));
                else if (reg == def[(pc - 8u) & kMask]) replace_all(lcode, std::format("r.vi[{}]", reg), "bk");
            }
        }
        if (hi & 0x80000000u) body += std::format("r.i = {}u; ", lo);
        else if (!l.supported) body += std::format("vu::interpret(1, {}u); return; ", pc);
        else body += lcode;
        if (keep_bk.count(pc)) body += "bk = next_bk; ";
        if (set_bi.count(pc)) body += std::format("bi = {}u; ", std::max(def[pc], 0));
        body += u.post;
        if (!(hi & 0x80000000u) && l.supported) body += l.after_upper;
        o += std::format("{}: {{ ++fl.t; ", label(pc));
        // waits count toward the clip flags only
        if (any_clip)
            if (const std::uint32_t wait = ps2::vu::stall(p.code.data(), kMask, pc)) o += std::format("fl.stalls += {}u; ", wait);
        if (any_q && ps2::vu::reads_q(hi)) {
            const ps2::vu::QRead kind = ps2::vu::q_read_kind(p.code.data(), kMask, pc);
            if (kind == ps2::vu::kQNew) o += "fl.flush_q(r); ";
            else if (kind == ps2::vu::kQDynamic) o += "fl.sync_q(r); ";
        }
        o += body;
        const int lower_write = (hi & 0x80000000u) || !l.supported ? -1 : l.writes;
        if (lower_write >= 0 && shadowed.count(lower_write)) o += std::format("{} = vfix(vload({})); ", shadow(lower_write), raw(lower_write));
        if (u.target >= 0 && u.target != lower_write && shadowed.count(u.target)) {
            if (!u.normalized) o += std::format("{} = vfix(vload({})); ", shadow(u.target), raw(u.target));
            else if (u.mask == 0xF) o += std::format("{} = uv; ", shadow(u.target));
            else o += std::format("{0} = vsel({0}, uv, {1}); ", shadow(u.target), lane_mask(u.mask));
        }
        if (hi & 0x40000000u) o += "ending = true; ";
        o += "}\n";
        const std::uint32_t prev = (pc - 8u) & kMask;
        if (in.count(prev)) {
            const Lower &pl = lowers[prev];
            const std::uint32_t phi = word(p.code, prev + 4);
            if (phi & 0x40000000u) {
                const std::string after = std::format("{}u", (pc + 8u) & kMask);
                const std::string tpc = pl.branch ? std::format("pend ? {}u : {}", pl.target & kMask, after) : pl.jump ? "pendj ? jpc : " + after : after;
                o += std::format("    if (ending) {{ r.tpc = {}; return; }}\n", tpc);
            }
            if (pl.branch) o += std::format("    if (pend) {{ pend = false; goto {}; }}\n", label(pl.target));
            if (pl.jump) o += "    if (pendj) { pendj = false; goto dispatch; }\n";
        }
        const std::uint32_t next = (pc + 8u) & kMask;
        if (!in.count(next)) o += std::format("    vu::interpret(1, {}u);\n    return;\n", next);
    }
    o += "dispatch:\n    vu::interpret(1, jpc);\n    return;\n}\n\n";
    if (any_q) {
        replace_all(o, "vu::interpret(", "fl.flush_q(r); vu::interpret(");
        replace_all(o, "r.tpc = ", "fl.flush_q(r); r.tpc = ");
    }
    if (g_unit == 0) {
        for (const char *call : {"vu::interpret(", "vu::top(", "vu::itop(", "vu::kick("}) replace_all(o, std::string(call) + "1", std::string(call) + "0");
        replace_all(o, "qword(mem, ", "qword0(mem, ");
        // The interpreter's arithmetic instead of the host's (vu_ops.hpp, the x functions).
        for (const char *op : {"fix(", "addn(", "subn(", "muln(", "maddn(", "msubn(", "add(", "sub(", "mul(", "madd(", "msub("})
            replace_all(o, std::string("v") + op, std::string("x") + op);
    }
    if (!std::getenv("VURECOMP_NO_LOCAL_VF")) o = local_vf(o);
    return local_vi(o);
}

// A VU1 program three times over: the exact translation (name_exact), the fast variant (name_fast,
// see vu_ops.hpp Fast: plain host arithmetic, with what it changes noted so it can be taken back)
// and the function the table names, which tries the fast one and falls back.
std::string with_fast(const std::string &body, const std::string &name) {
    const std::string head = std::format("void {}(Vu0Regs &r, std::uint8_t *mem) {{\n", name);
    if (body.rfind(head, 0) != 0) return body;
    std::string exact = body;
    exact.replace(0, head.size(), std::format("static void {}_exact(Vu0Regs &r, std::uint8_t *mem) {{\n", name));
    std::string fast = body;
    fast.replace(0, head.size(), std::format("static bool {}_fast(Vu0Regs &r, std::uint8_t *mem, Fast &fx) {{\n", name));
    replace_all(fast, "vfix(", "fx.vet(");
    for (const char *op : {"addn(", "subn(", "muln(", "maddn(", "msubn("}) replace_all(fast, std::string("v") + op, std::string("q") + op);
    replace_all(fast, "std::uint8_t *q = qword(mem, ", "std::uint8_t *q = fx.write(");
    // Before anything leaves the program, what led to it has to be sound.
    replace_all(fast, "vu::kick(1, ", "if (!fx.good()) return false; ++fx.kicks; vu::kick(1, ");
    replace_all(fast, "vu::interpret(1, ", "if (!fx.good()) return false; vu::interpret(1, ");
    replace_all(fast, "return;", "return fx.good();");
    const std::string pick = std::format("void {0}(Vu0Regs &r, std::uint8_t *mem) {{\n    if (fast_enabled()) {{\n        Fast fx(r, mem);\n        if (fx.finish({0}_fast(r, mem, fx))) return;\n    }}\n"
                                         "    {0}_exact(r, mem);\n    skip_kicks(0);\n}}\n\n",
                                         name);
    return exact + fast + pick;
}

// Translates the programs recorded in in_dir for one unit into out_dir/vu<unit>_NNN.cpp and returns
// the table rows and declarations for them.
struct Translated {
    std::string declarations, rows;
    std::size_t count = 0, targets = 0;
};

// The programs a game carries: its files hold them as VIF packets (MPG: how many instructions, to which
// address, then the instructions), one after another when a program is longer than one packet takes.
struct Carried {
    std::uint32_t from = 0, to = 0;
    std::vector<std::uint8_t> code;
};

std::vector<Carried> carried_in(const fs::path &file) {
    std::ifstream f(file, std::ios::binary);
    const std::vector<std::uint8_t> d((std::istreambuf_iterator<char>(f)), {});
    const auto at32 = [&](std::size_t at) {
        std::uint32_t v;
        std::memcpy(&v, d.data() + at, 4);
        return v;
    };
    std::vector<Carried> out;
    std::size_t last_end = 0;
    for (std::size_t at = 4; at + 12 <= d.size();) {     // (the instructions are 8 bytes each, and aligned)
        const std::uint32_t w = at32(at), count = (w >> 16 & 255u) ? w >> 16 & 255u : 256u, address = (w & 0xFFFFu) * 8u;
        const std::size_t end = at + 4 + count * 8;
        bool fits = (w >> 24 & 0x7Fu) == 0x4Au && end <= d.size() && address + count * 8 <= 16384u;
        // An upper instruction never has bits 25 and 26, and some of them are always nops.
        std::uint32_t nops = 0;
        for (std::uint32_t i = 0; fits && i < count; ++i) {
            const std::uint32_t lo = at32(at + 4 + i * 8), hi = at32(at + 8 + i * 8);
            fits = !(hi & 0x06000000u);
            nops += (hi & 0x7FFu) == 0x2FFu || lo == 0x8000033Cu;
        }
        if (!fits || nops * 8 < count) {
            at += 8;
            continue;
        }
        if (!out.empty() && out.back().to == address && at - last_end <= 32) {
            out.back().to += count * 8;
        } else {
            out.push_back({address, address + count * 8, {}});
        }
        out.back().code.insert(out.back().code.end(), d.begin() + static_cast<std::ptrdiff_t>(at + 4), d.begin() + static_cast<std::ptrdiff_t>(end));
        last_end = end;
        at = (end + 7) / 8 * 8 + 4;
        if (at < end) at += 8;
    }
    return out;
}

// Where a carried program may be started: at its beginning, and wherever there is code that nothing
// started before leads to (what goes on after an end, tables of jumps, targets of computed jumps).
std::vector<Program> starts_of(const Carried &k, const std::vector<std::uint8_t> &around) {
    std::vector<std::uint8_t> code = around;
    std::copy(k.code.begin(), k.code.end(), code.begin() + k.from);
    std::vector<Program> out;
    std::set<std::uint32_t> seen;
    for (std::uint32_t pc = k.from; pc < k.to; pc += 8) {
        if (word(code, pc) == 0 && word(code, pc + 4) == 0) continue;
        // (also where a program goes on after an end, and among the jumps a program begins with)
        const auto upper = [&](std::uint32_t back) { return pc >= k.from + back ? word(code, pc - back + 4) : 0u; };
        const bool goes_on = (upper(16) & 0x40000000u) != 0;
        const auto jump_at = [&](std::uint32_t back) { return pc >= k.from + back && !(upper(back) & 0x80000000u) && ps2::vu::is_branch(word(code, pc - back)) && ps2::vu::is_unconditional(word(code, pc - back)); };
        const bool among = pc < k.from + 0x130 && (jump_at(8) || jump_at(16));
        if (seen.count(pc) && !goes_on && !among) continue;
        const std::vector<std::uint32_t> pcs = ps2::vu::reachable(code.data(), kMask, pc);
        bool ends = false, whole = true;
        for (const std::uint32_t at : pcs) {
            seen.insert(at);
            const std::uint32_t lo = word(code, at), hi = word(code, at + 4);
            ends |= (hi & 0x40000000u) != 0 || (!(hi & 0x80000000u) && ps2::vu::is_jump_register(lo));
            whole &= !(hi & 0x06000000u);
        }
        if (!ends || !whole || ps2::vu::branch_in_delay_slot(code.data(), kMask, pc)) continue;
        out.push_back(Program{ps2::vu::program_key(code.data(), pcs, pc), pc, code});
    }
    return out;
}

Translated translate(const fs::path &in_dir, const fs::path &out_dir, int unit, const std::vector<fs::path> &files) {
    g_unit = unit;
    kMask = unit ? 16383u : 4095u;
    Translated t;
    std::vector<Program> programs;
    if (fs::is_directory(in_dir))
        for (const auto &e : fs::directory_iterator(in_dir)) {
            if (e.path().extension() != ".bin") continue;
            unsigned long long key = 0;
            unsigned entry = 0;
            if (std::sscanf(e.path().stem().string().c_str(), "%llx_%x", &key, &entry) != 2) continue;
            std::ifstream f(e.path(), std::ios::binary);
            Program p{key, entry, std::vector<std::uint8_t>(kMask + 1)};
            f.read(reinterpret_cast<char *>(p.code.data()), static_cast<std::streamsize>(p.code.size()));
            const auto pcs = ps2::vu::reachable(p.code.data(), kMask, entry);
            if (ps2::vu::program_key(p.code.data(), pcs, entry) != key) {
                std::fprintf(stderr, "%s: key mismatch, skipped\n", e.path().filename().string().c_str());
                continue;
            }
            if (ps2::vu::branch_in_delay_slot(p.code.data(), kMask, entry)) continue;
            p.met = true;
            programs.push_back(std::move(p));
        }
    std::set<std::uint64_t> keys;
    for (const Program &p : programs) keys.insert(p.key);
    const std::set<std::uint64_t> played = keys;
    std::set<std::uint64_t> found;
    // What the game's files carry. The small programs that stay in place (each a packet of its own that no
    // other one covers) are there for all the others, which call into them.
    std::vector<Carried> carried;
    for (const fs::path &file : files) {
        const std::vector<Carried> more = carried_in(file);
        std::vector<std::uint8_t> around(kMask + 1);
        for (const Carried &k : more)
            if (std::none_of(more.begin(), more.end(), [&](const Carried &o) { return &o != &k && o.from < k.to && k.from < o.to; }) && k.to <= around.size()) std::copy(k.code.begin(), k.code.end(), around.begin() + k.from);
        for (const Carried &k : more) {
            if (k.to > kMask + 1) continue;
            for (Program &p : starts_of(k, around)) {
                found.insert(p.key);
                if (keys.insert(p.key).second) programs.push_back(std::move(p));
            }
        }
        carried.insert(carried.end(), more.begin(), more.end());
    }
    if (!files.empty()) {
        std::size_t both = 0;
        for (const std::uint64_t key : played) both += found.count(key);
        std::printf("VU%d: %zu programs in the game's files, %zu starts; %zu of the %zu met in play are among them\n", unit, carried.size(), found.size(), both, played.size());
    }
    const std::size_t recorded = programs.size();
    for (std::size_t i = 0; i < recorded; ++i) {
        std::set<std::uint32_t> targets;
        for (std::uint32_t pc : ps2::vu::reachable(programs[i].code.data(), kMask, programs[i].entry)) {
            const std::uint32_t lo = word(programs[i].code, pc), hi = word(programs[i].code, pc + 4);
            if (hi & 0x80000000u) continue;
            const std::uint32_t op = lo >> 25;
            if (op == 0x21 || op == 0x25) targets.insert((pc + 16u) & kMask);
            if (op == 0x08 && ((lo >> 11) & 15u) == 0) targets.insert(((((lo >> 10) & 0x7800u) | (lo & 0x7FFu)) * 8u) & kMask);
        }
        for (std::uint32_t target : targets) {
            const std::uint64_t key = ps2::vu::program_key(programs[i].code.data(), ps2::vu::reachable(programs[i].code.data(), kMask, target), target);
            if (ps2::vu::branch_in_delay_slot(programs[i].code.data(), kMask, target)) continue;
            if (keys.insert(key).second) programs.push_back(Program{key, target, programs[i].code, programs[i].met});
        }
    }
    std::sort(programs.begin(), programs.end(), [](const Program &a, const Program &b) { return a.key < b.key; });
    const std::string prefix = std::format("vu{}_", unit);
    for (const auto &e : fs::directory_iterator(out_dir))
        if (e.path().filename().string().rfind(prefix, 0) == 0) fs::remove(e.path());
    const std::size_t per_file = 16;
    if (unit == 0 && std::getenv("PS2_VU0_FLAGS_UNREAD")) {
        g_vu0_flags_unread = true;
        for (const Program &p : programs)
            for (const std::uint32_t pc : ps2::vu::reachable(p.code.data(), kMask, p.entry))
                if (!(word(p.code, pc + 4) & 0x80000000u) && lower(word(p.code, pc), pc).reads_flags) g_vu0_flags_unread = false;
        std::printf("VU0 programs %s the status and MAC flags\n", g_vu0_flags_unread ? "leave out" : "keep");
    }
    for (std::size_t first = 0; first < programs.size(); first += per_file) {
        std::string text = "#include \"ps2/vu_ops.hpp\"\n\nnamespace gen {\n\nusing namespace ps2;\nusing namespace ps2::vuops;\n\n";
        for (std::size_t i = first; i < std::min(programs.size(), first + per_file); ++i) {
            std::string name;
            const std::string body = generate(programs[i], name);
            text += unit == 1 && programs[i].met && !std::getenv("VURECOMP_NO_FAST") ? with_fast(body, name) : body;
            t.declarations += std::format("void {}(ps2::Vu0Regs &r, std::uint8_t *mem);\n", name);
            t.rows += std::format("    {{0x{:016X}ull, {}}},\n", programs[i].key, name);
        }
        text += "}\n";
        std::ofstream(out_dir / std::format("{}{:03}.cpp", prefix, first / per_file)) << text;
    }
    t.count = programs.size();
    t.targets = programs.size() - recorded;
    return t;
}

}

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: vurecomp <recorded VU1 programs dir> <out dir> [<recorded VU0 programs dir> [<file that carries VU1 programs>...]]\n");
        return 1;
    }
    const fs::path out_dir = argv[2];
    fs::create_directories(out_dir);
    std::vector<fs::path> files;     // (a folder: every .bin in it)
    for (int i = 4; i < argc; ++i) {
        if (!fs::is_directory(argv[i])) files.push_back(argv[i]);
        else
            for (const auto &e : fs::directory_iterator(argv[i]))
                if (e.path().extension() == ".bin") files.push_back(e.path());
    }
    std::sort(files.begin(), files.end());
    const Translated vu1 = translate(argv[1], out_dir, 1, files);
    const Translated vu0 = argc > 3 ? translate(argv[3], out_dir, 0, {}) : Translated{};
    std::string table = "#include \"ps2/vu_ops.hpp\"\n\nnamespace gen {\n" + vu1.declarations + vu0.declarations;
    table += "\nconst ps2::vu::Program kVuPrograms[] = {\n" + vu1.rows;
    if (!vu1.count) table += "    {0, nullptr},\n";
    table += "};\n\nconst ps2::vu::Program kVu0Programs[] = {\n" + vu0.rows;
    if (!vu0.count) table += "    {0, nullptr},\n";
    table += std::format("}};\n\n}}\n\nvoid register_generated_vu() {{\n    ps2::vu::register_programs(gen::kVuPrograms, {}u);\n    ps2::vu::register_programs0(gen::kVu0Programs, {}u);\n}}\n",
                         vu1.count, vu0.count);
    std::ofstream(out_dir / "vu1_table.cpp") << table;
    std::printf("%zu VU1 programs, %zu of them jump targets; %zu VU0 programs, %zu of them jump targets\n", vu1.count, vu1.targets, vu0.count, vu0.targets);
    return 0;
}
