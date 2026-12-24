#include "soldier_mesh.hpp"

#include "vu_units.hpp"

#include "ps2/cpu.hpp"

#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <unordered_map>

namespace ps2::soldier {

namespace {

std::uint32_t bits(float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    return v;
}
float number(std::uint32_t v) {
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

// Registers a strip's packet may set ahead of it: texture, clamp and blending (vu_units.cpp bake).
bool plain_register(std::uint32_t reg) {
    switch (reg) {
    case 0x06: case 0x07: case 0x08: case 0x09: case 0x14: case 0x15: case 0x16: case 0x17: case 0x34: case 0x35: case 0x36: case 0x37: case 0x3B: case 0x3F: return true;
    default: return false;
    }
}

// One strip as uploaded to TOPS: which quadwords there are, and what is in them.
struct Upload {
    std::uint32_t q[1024][4];
    std::bitset<1024> have;
};

bool add_strip(Mesh &m, const Upload &u) {
    const auto quad = [&](std::uint32_t at) -> const std::uint32_t * { return at < 1024 && u.have[at] ? u.q[at] : nullptr; };
    const std::uint32_t *head[4];
    for (std::uint32_t k = 0; k < 4; ++k)
        if (!(head[k] = quad(k))) return false;
    // Two register writes, then the strip's tag.
    const std::uint64_t tag0 = head[0][0] | (static_cast<std::uint64_t>(head[0][1]) << 32), tag3 = head[3][0] | (static_cast<std::uint64_t>(head[3][1]) << 32);
    if ((tag0 & 0x7FFFu) != 2 || (tag0 >> 15) & 1u || (tag0 >> 46) & 1u || (tag0 >> 58) != 4 || (head[0][2] & 0xFu) != 0xEu) return false;                // NLOOP 2, no EOP, no PRE, packed, one register: A+D
    if (!((tag3 >> 15) & 1u) || !((tag3 >> 46) & 1u) || (tag3 >> 58) != 12 || (head[3][2] & 0xFFFu) != 0x412u) return false;                                 // EOP, PRE, packed, three: ST RGBAQ XYZF2
    const std::uint32_t count = head[3][0] & 0x7FFFu, prim = static_cast<std::uint32_t>(tag3 >> 47) & 0x7FFu;
    if (count < 3 || count > 75 || (prim & 0x100u) || ((prim & 7u) != 3u && (prim & 7u) != 4u)) return false;
    Mesh::Look look;
    look.prim = prim;
    look.reg_count = 2;
    for (std::uint32_t k = 0; k < 2; ++k) {
        look.regs[k] = head[1 + k][2] & 0xFFu;
        look.values[k] = head[1 + k][0] | (static_cast<std::uint64_t>(head[1 + k][1]) << 32);
        if (!plain_register(look.regs[k])) return false;
    }
    const bool list = (prim & 7u) == 3u;
    const std::uint32_t first = static_cast<std::uint32_t>(m.vertices.size() / kVertexWords);
    std::uint32_t at = 4, triangles = 0;
    for (std::uint32_t v = 0; v < count; ++v) {
        const std::uint32_t *a = quad(at++);
        if (!a) return false;
        const std::uint32_t influences = a[3] & 0xFFFFu, own = a[2] & 0xFFFFu;
        if (influences < 1 || influences > 3) return false;
        const bool ends = list ? v % 3 == 2 : v >= 2;
        if (ends && !(own & 0x8000u)) ++triangles;
        m.vertices.insert(m.vertices.end(), {a[0], a[1], own | ((influences - 1) << 16) | (v == 0 ? 1u << 18 : 0u) | (ends ? 1u << 19 : 0u), static_cast<std::uint32_t>(m.influences.size())});
        for (std::uint32_t k = 0; k < influences; ++k) {
            const std::uint32_t *n = quad(at++), *p = quad(at++);
            if (!n || !p) return false;
            const std::uint32_t row = n[3] & 0xFFFFu;
            if (row + 4 > kMostRows) return false;
            m.rows = std::max(m.rows, row + 4);
            m.influences.insert(m.influences.end(), {n[0], n[1], n[2], row, p[0], p[1], p[2], p[3]});
        }
    }
    const std::uint32_t strip = static_cast<std::uint32_t>(m.strip_first.size());
    m.strip_first.push_back(first);
    Mesh::Look *last = m.looks.empty() ? nullptr : &m.looks.back();
    if (last && last->strips < 128 && last->prim == look.prim && last->regs[0] == look.regs[0] && last->regs[1] == look.regs[1] && last->values[0] == look.values[0] && last->values[1] == look.values[1]) {
        ++last->strips;
        last->vertices += count;
        last->triangles += triangles;
        return true;
    }
    look.first_strip = strip;
    look.strips = 1;
    look.first_vertex = first;
    look.vertices = count;
    look.triangles = triangles;
    m.looks.push_back(look);
    return true;
}

// What of vertices [first, first + count) hangs on which bone, and how far from it: added to m.bones.
bool add_bones(Mesh &m, std::uint32_t first, std::uint32_t count) {
    {
        struct Span {
            float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        };
        std::map<std::uint32_t, Span> spans;
        for (std::uint32_t v = first; v < first + count; ++v) {
            const std::uint32_t *w = &m.vertices[static_cast<std::size_t>(v) * kVertexWords], n = ((w[2] >> 16) & 3u) + 1;
            float sum = 0.0f;
            for (std::uint32_t k = 0; k < n; ++k) {
                const std::uint32_t *i = &m.influences[w[3] + static_cast<std::size_t>(k) * kInfluenceWords];
                const float weight = number(i[7]);
                sum += weight;
                if (!(weight > 1e-5f)) {
                    if (weight == 0.0f && !(i[4] & 0x7FFFFFFFu) && !(i[5] & 0x7FFFFFFFu) && !(i[6] & 0x7FFFFFFFu)) continue;  // adds nothing
                    return false;
                }
                Span &s = spans[i[3]];
                for (int a = 0; a < 3; ++a) {
                    const float x = number(i[4 + a]) / weight;
                    s.lo[a] = std::min(s.lo[a], x);
                    s.hi[a] = std::max(s.hi[a], x);
                }
            }
            if (!(std::fabs(sum - 1.0f) < 0.01f)) return false;  // (the box counts on places between the bones' own)
        }
        for (const auto &[row, s] : spans) {
            const float d[3] = {(s.hi[0] - s.lo[0]) * 0.5f, (s.hi[1] - s.lo[1]) * 0.5f, (s.hi[2] - s.lo[2]) * 0.5f};
            m.bones.push_back({row, s.lo[0] + d[0], s.lo[1] + d[1], s.lo[2] + d[2], d[0] * 1.01f + 1e-4f, d[1] * 1.01f + 1e-4f, d[2] * 1.01f + 1e-4f});
        }
    }
    return true;
}

bool find_bones(Mesh &m) {
    for (Mesh::Look &l : m.looks) {
        l.first_bone = static_cast<std::uint32_t>(m.bones.size());
        if (!add_bones(m, l.first_vertex, l.vertices)) return false;
        l.bones = static_cast<std::uint32_t>(m.bones.size()) - l.first_bone;
    }
    return true;
}

}

const Mesh *mesh_of(const vu::units::Block &block, const std::uint8_t *data) {
    auto m = std::make_unique<Mesh>();
    auto u = std::make_unique<Upload>();
    for (const vu::units::BlockStep &s : block.steps) {
        if (s.at + s.qwords > 1024u) return nullptr;
        std::memcpy(u->q[s.at], data + s.from, static_cast<std::size_t>(s.qwords) * 16);
        for (std::uint32_t k = 0; k < s.qwords; ++k) u->have[s.at + k] = true;
        if (!s.fn) continue;
        if (!add_strip(*m, *u)) return nullptr;
        u->have.reset();  // the next strip goes to the other half
    }
    m->strip_first.push_back(static_cast<std::uint32_t>(m->vertices.size() / kVertexWords));
    if (m->looks.empty() || !find_bones(*m)) return nullptr;
    // The same model loaded again (every battle does): the mesh there is.
    std::uint64_t h = 0xCBF29CE484222325ull;
    const auto mix = [&](std::uint64_t v) { h = (h ^ v) * 0x100000001B3ull; };
    for (std::uint32_t v : m->vertices) mix(v);
    for (std::uint32_t v : m->influences) mix(v);
    for (const Mesh::Look &l : m->looks) mix(l.prim), mix(l.vertices), mix(l.regs[0]), mix(l.regs[1]), mix(l.values[0]), mix(l.values[1]);
    static std::unordered_map<std::uint64_t, std::unique_ptr<Mesh>> known;  // (the VIF1 thread's)
    std::unique_ptr<Mesh> &k = known[h];
    if (!k) k = std::move(m);
    return k.get();
}

bool pose_fits(const Vu0Regs &r) { return r.vi[8] == 0x7FFFu && r.vf[0].w[3] == 0x3F800000u; }

std::uint32_t pose_words(std::uint32_t rows) { return (kPoseHeader + 2 * rows) * 4; }

namespace {
void header(const Vu0Regs &r, std::uint32_t *w) {
    std::memcpy(w, &r.vf[12], 4 * 16);
    std::memcpy(w + 16, &r.vf[25], 16);
    std::memcpy(w + 20, &r.vf[29], 16);
    w[16] = w[17] = 0;  // (left over from the last vertex)
    w[24] = r.vf[2].w[2];
    w[25] = r.vf[2].w[3];
    w[26] = r.vf[19].w[3];
    w[27] = r.vi[10] | (static_cast<std::uint32_t>(r.vi[15]) << 16);
}
}

void take_pose(Pose &p, const Vu0Regs &r, const std::uint8_t *image) {
    header(r, p.data);
    p.data[28] = p.rows;
    p.data[29] = p.data[30] = p.data[31] = 0;
    std::memcpy(p.data + kPoseHeader * 4, image + kLightRows * 16, static_cast<std::size_t>(p.rows) * 16);
    std::memcpy(p.data + (kPoseHeader + p.rows) * 4, image + kPlaceRows * 16, static_cast<std::size_t>(p.rows) * 16);
}

bool same_registers(const Pose &p, const Vu0Regs &r) {
    std::uint32_t now[28];
    header(r, now);
    return std::memcmp(now, p.data, sizeof now) == 0;
}

void look_box(const Mesh &m, const Mesh::Look &l, const Pose &p, int box[4]) {
    constexpr int kFar = 1 << 28;
    const auto *place = reinterpret_cast<const float *>(p.data + (kPoseHeader + p.rows) * 4);
    float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
    for (std::uint32_t k = l.first_bone; k < l.first_bone + l.bones; ++k) {
        const Mesh::Bone &b = m.bones[k];
        const float *a = place + static_cast<std::size_t>(b.row) * 4, *c = a + 4, *d = a + 8, *e = a + 12;
        const auto middle = [&](int i) { return a[i] * b.x + c[i] * b.y + d[i] * b.z + e[i]; };
        const auto reach = [&](int i) { return std::fabs(a[i]) * b.hx + std::fabs(c[i]) * b.hy + std::fabs(d[i]) * b.hz; };
        const float w = middle(3), wr = reach(3), near_w = w - wr, far_w = w + wr;
        if (!(near_w > 1e-3f)) {
            box[0] = box[1] = -kFar;
            box[2] = box[3] = kFar;
            return;
        }
        for (int i = 0; i < 2; ++i) {
            const float x = middle(i), xr = reach(i);
            lo[i] = std::min(lo[i], std::min((x - xr) / near_w, (x - xr) / far_w));
            hi[i] = std::max(hi[i], std::max((x + xr) / near_w, (x + xr) / far_w));
        }
    }
    for (int i = 0; i < 2; ++i) {
        box[i] = static_cast<int>(std::floor(std::clamp(lo[i] * 16.0f, -1e8f, 1e8f))) - 16;
        box[2 + i] = static_cast<int>(std::ceil(std::clamp(hi[i] * 16.0f, -1e8f, 1e8f))) + 16;
    }
}

std::uint32_t strip_packet(const Mesh &m, const Mesh::Look &l, std::uint32_t strip, const Pose &p, std::uint8_t *out) {
    const auto *reg = reinterpret_cast<const float *>(p.data), *light = reg + kPoseHeader * 4, *place = light + static_cast<std::size_t>(p.rows) * 4;
    const std::uint32_t first = m.strip_first[strip], count = m.strip_first[strip + 1] - first;
    const auto put = [&](std::uint32_t at, std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
        const std::uint32_t q[4] = {a, b, c, d};
        std::memcpy(out + static_cast<std::size_t>(at) * 16, q, 16);
    };
    put(0, 2, 1u << 28, 0xE, 0);
    for (std::uint32_t k = 0; k < 2; ++k) put(1 + k, static_cast<std::uint32_t>(l.values[k]), static_cast<std::uint32_t>(l.values[k] >> 32), l.regs[k], 0);
    const std::uint64_t tag = count | 0x8000u | (1ull << 46) | (static_cast<std::uint64_t>(l.prim) << 47) | (3ull << 60);
    put(3, static_cast<std::uint32_t>(tag), static_cast<std::uint32_t>(tag >> 32), 0x412, 0);
    bool out_before = false;
    std::uint32_t at = 4;
    for (std::uint32_t v = first; v < first + count; ++v) {
        const std::uint32_t *w = &m.vertices[static_cast<std::size_t>(v) * kVertexWords], n = ((w[2] >> 16) & 3u) + 1;
        float P[4] = {}, N[3] = {};
        for (std::uint32_t k = 0; k < n; ++k) {
            const std::uint32_t *i = &m.influences[w[3] + static_cast<std::size_t>(k) * kInfluenceWords];
            const float *L = light + static_cast<std::size_t>(i[3]) * 4, *M = place + static_cast<std::size_t>(i[3]) * 4;
            for (int a = 0; a < 3; ++a) N[a] += L[a] * number(i[0]) + L[4 + a] * number(i[1]) + L[8 + a] * number(i[2]);
            for (int a = 0; a < 4; ++a) P[a] += M[a] * number(i[4]) + M[4 + a] * number(i[5]) + M[8 + a] * number(i[6]) + M[12 + a] * number(i[7]);
        }
        std::uint32_t colour[3];
        for (int a = 0; a < 3; ++a) {
            const float c = reg[a] * std::max(N[0], 0.0f) + reg[4 + a] * std::max(N[1], 0.0f) + reg[8 + a] * std::max(N[2], 0.0f) + reg[12 + a];
            colour[a] = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::min(c, reg[20 + a])));
        }
        const float shift = reg[18] * P[3], limit = std::fabs(reg[19] * P[3]);
        const bool outside = P[2] > std::fabs(reg[25]) || std::fabs(P[0] - shift) > limit || std::fabs(P[1] - shift) > limit;
        const std::uint32_t word = ((outside || (v > first && out_before) ? p.data[27] >> 16 : w[2]) + p.data[27]) & 0xFFFFu;
        out_before = outside;
        const float q = 1.0f / P[3];
        const auto fixed = [&](float x) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(std::clamp(x * q * 16.0f, -2147483648.0f, 2147483520.0f))); };
        put(at++, w[0], w[1], p.data[24], 0);
        put(at++, colour[0], colour[1], colour[2], p.data[26]);
        put(at++, fixed(P[0]), fixed(P[1]), fixed(P[2]), word);
    }
    return at;
}

}
