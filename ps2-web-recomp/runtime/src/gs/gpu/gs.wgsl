struct Params {
    v: array<vec4<u32>, 16>,
}

@group(0) @binding(0) var<storage, read_write> vram: array<atomic<u32>>;
@group(0) @binding(1) var<storage, read> tables: array<u32>;
@group(0) @binding(2) var<uniform> params: Params;
@group(0) @binding(3) var<storage, read> data: array<u32>;
@group(0) @binding(4) var<storage, read_write> clut: array<u32>;
@group(0) @binding(5) var<storage, read_write> scratch: array<u32>;
@group(0) @binding(6) var<storage, read> cache: array<u32>;
@group(0) @binding(7) var<storage, read_write> decoded: array<u32>;

// Between these marks: also part of hw.wgsl (gpu.cpp puts it there, with vram read-only).
// [hw
override SCALE: u32 = 1u;
// PS2_RASTER_TEST (cost probes, wrong picture): 1 = list walk and bounds only, 2 = no plot,
// 3 = no texture sampling, 4 = no VRAM stores, 5 = no z test read.
override RASTER_TEST: u32 = 0u;
// PS2_LIST_CAP=n (probe, wrong picture): walk at most n primitives of each tile list.
override LIST_CAP: u32 = 0u;

// The same programs without what a batch has no use for (gpu.cpp lean_of): a program this size keeps so much at hand for
// each pixel that the card works on few of them at a time. 0: everything. 1: triangles and sprites, a 32-bit frame, decoded
// textures, the pixel cache, none of the rarer tests. 2: as 1, and the smooth look of letters and menu pictures. 3: one
// sprite without a texture that fills colour and z outright (the picture's clear). 4: as 1, for many solid triangles over
// each other (raster's search for the one in front).
override LEAN: u32 = 0u;

const PSMCT32: u32 = 0x00u;
const PSMCT24: u32 = 0x01u;
const PSMCT16: u32 = 0x02u;
const PSMCT16S: u32 = 0x0Au;
const PSMT8: u32 = 0x13u;
const PSMT4: u32 = 0x14u;
const PSMT8H: u32 = 0x1Bu;
const PSMT4HL: u32 = 0x24u;
const PSMT4HH: u32 = 0x2Cu;
const PSMZ32: u32 = 0x30u;
const PSMZ24: u32 = 0x31u;
const PSMZ16: u32 = 0x32u;
const PSMZ16S: u32 = 0x3Au;

const T_OFF32: u32 = 0u;
const T_OFFZ32: u32 = 2048u;
const T_OFF16: u32 = 4096u;
const T_OFF16S: u32 = 8192u;
const T_OFFZ16: u32 = 12288u;
const T_OFFZ16S: u32 = 16384u;
const T_OFF8: u32 = 20480u;
const T_OFF4: u32 = 28672u;

const CLUT_ENTRIES: u32 = 512u;

fn prm(i: u32) -> u32 {
    return params.v[i / 4u][i % 4u];
}

struct Loc {
    word: u32,
    shift: u32,
    mask: u32,
}

fn page_addr(bp: u32, bw: u32, x: u32, y: u32, pw: u32, ph: u32) -> u32 {
    let per_row = max(1u, bw * 64u / pw);
    return bp * 256u + ((x / pw) + (y / ph) * per_row) * 8192u;
}

fn locate(psm: u32, bp: u32, bw: u32, x: u32, y: u32) -> Loc {
    var a = 0u;
    var shift = 0u;
    var mask = 0xFFFFFFFFu;
    switch psm {
        case 0x30u {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFFZ32 + (y & 31u) * 64u + (x & 63u)];
        }
        case 0x31u {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFFZ32 + (y & 31u) * 64u + (x & 63u)];
            mask = 0xFFFFFFu;
        }
        case 0x01u {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFF32 + (y & 31u) * 64u + (x & 63u)];
            mask = 0xFFFFFFu;
        }
        case 0x02u {
            a = page_addr(bp, bw, x, y, 64u, 64u) + tables[T_OFF16 + (y & 63u) * 64u + (x & 63u)];
            shift = (a & 2u) * 8u;
            mask = 0xFFFFu;
        }
        case 0x0Au {
            a = page_addr(bp, bw, x, y, 64u, 64u) + tables[T_OFF16S + (y & 63u) * 64u + (x & 63u)];
            shift = (a & 2u) * 8u;
            mask = 0xFFFFu;
        }
        case 0x32u {
            a = page_addr(bp, bw, x, y, 64u, 64u) + tables[T_OFFZ16 + (y & 63u) * 64u + (x & 63u)];
            shift = (a & 2u) * 8u;
            mask = 0xFFFFu;
        }
        case 0x3Au {
            a = page_addr(bp, bw, x, y, 64u, 64u) + tables[T_OFFZ16S + (y & 63u) * 64u + (x & 63u)];
            shift = (a & 2u) * 8u;
            mask = 0xFFFFu;
        }
        case 0x13u {
            a = page_addr(bp, bw, x, y, 128u, 64u) + tables[T_OFF8 + (y & 63u) * 128u + (x & 127u)];
            shift = (a & 3u) * 8u;
            mask = 0xFFu;
        }
        case 0x14u {
            let n = tables[T_OFF4 + (y & 127u) * 128u + (x & 127u)];
            a = page_addr(bp, bw, x, y, 128u, 128u) + n / 2u;
            shift = (a & 3u) * 8u + (n & 1u) * 4u;
            mask = 0xFu;
        }
        case 0x1Bu {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFF32 + (y & 31u) * 64u + (x & 63u)];
            shift = 24u;
            mask = 0xFFu;
        }
        case 0x24u {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFF32 + (y & 31u) * 64u + (x & 63u)];
            shift = 24u;
            mask = 0xFu;
        }
        case 0x2Cu {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFF32 + (y & 31u) * 64u + (x & 63u)];
            shift = 28u;
            mask = 0xFu;
        }
        default {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFF32 + (y & 31u) * 64u + (x & 63u)];
        }
    }
    return Loc((a & 0x3FFFFFu) >> 2u, shift, mask);
}

struct Fmt {
    base: u32,
    per_row: u32,
    table: u32,
    bits: u32,
    mask: u32,
}

fn fmt_of(psm: u32, bp: u32, bw: u32) -> Fmt {
    var pws = 6u;
    var phs = 5u;
    var table = T_OFF32;
    var amask = 0u;
    var nbit = 0u;
    var fixed = 0u;
    var mask = 0xFFFFFFFFu;
    switch psm {
        case 0x30u {
            table = T_OFFZ32;
        }
        case 0x31u {
            table = T_OFFZ32;
            mask = 0xFFFFFFu;
        }
        case 0x01u {
            mask = 0xFFFFFFu;
        }
        case 0x02u {
            phs = 6u;
            table = T_OFF16;
            amask = 2u;
            mask = 0xFFFFu;
        }
        case 0x0Au {
            phs = 6u;
            table = T_OFF16S;
            amask = 2u;
            mask = 0xFFFFu;
        }
        case 0x32u {
            phs = 6u;
            table = T_OFFZ16;
            amask = 2u;
            mask = 0xFFFFu;
        }
        case 0x3Au {
            phs = 6u;
            table = T_OFFZ16S;
            amask = 2u;
            mask = 0xFFFFu;
        }
        case 0x13u {
            pws = 7u;
            phs = 6u;
            table = T_OFF8;
            amask = 3u;
            mask = 0xFFu;
        }
        case 0x14u {
            pws = 7u;
            phs = 7u;
            table = T_OFF4;
            amask = 3u;
            nbit = 1u;
            mask = 0xFu;
        }
        case 0x1Bu {
            fixed = 24u;
            mask = 0xFFu;
        }
        case 0x24u {
            fixed = 24u;
            mask = 0xFu;
        }
        case 0x2Cu {
            fixed = 28u;
            mask = 0xFu;
        }
        default {
        }
    }
    return Fmt(bp * 256u, max(1u, (bw * 64u) >> pws), table, pws | (phs << 4u) | (amask << 8u) | (nbit << 10u) | (fixed << 11u), mask);
}

fn addr(f: Fmt, x: u32, y: u32) -> Loc {
    let pws = f.bits & 15u;
    let phs = (f.bits >> 4u) & 15u;
    let amask = (f.bits >> 8u) & 3u;
    let nbit = (f.bits >> 10u) & 1u;
    let n = tables[f.table + ((y & ((1u << phs) - 1u)) << pws) + (x & ((1u << pws) - 1u))];
    let a = f.base + ((x >> pws) + (y >> phs) * f.per_row) * 8192u + (n >> nbit);
    return Loc((a & 0x3FFFFFu) >> 2u, (f.bits >> 11u) + (a & amask) * 8u + (n & nbit) * 4u, f.mask);
}

fn load_at(l: Loc, k: u32) -> u32 {
    return (atomicLoad(&vram[l.word * SCALE * SCALE + k]) >> l.shift) & l.mask;
}

// hw]

fn read_sample(psm: u32, bp: u32, bw: u32, x: u32, y: u32, k: u32) -> u32 {
    let l = locate(psm, bp, bw, x, y);
    return (atomicLoad(&vram[l.word * SCALE * SCALE + k]) >> l.shift) & l.mask;
}

fn read_pixel(psm: u32, bp: u32, bw: u32, x: u32, y: u32) -> u32 {
    return read_sample(psm, bp, bw, x, y, 0u);
}

fn store(l: Loc, k: u32, value: u32) {
    let w = l.word * SCALE * SCALE + k;
    if (l.mask == 0xFFFFFFFFu) {
        atomicStore(&vram[w], value);
        return;
    }
    atomicAnd(&vram[w], ~(l.mask << l.shift));
    atomicOr(&vram[w], (value & l.mask) << l.shift);
}

fn write_sample(psm: u32, bp: u32, bw: u32, x: u32, y: u32, k: u32, value: u32) {
    store(locate(psm, bp, bw, x, y), k, value);
}

fn write_pixel(psm: u32, bp: u32, bw: u32, x: u32, y: u32, value: u32) {
    let l = locate(psm, bp, bw, x, y);
    for (var k = 0u; k < SCALE * SCALE; k = k + 1u) {
        store(l, k, value);
    }
}

fn bits_at(offset: u32, bit: u32, count: u32) -> u32 {
    let w = offset + bit / 32u;
    let s = bit % 32u;
    var v = data[w] >> s;
    if (s + count > 32u) {
        v = v | (data[w + 1u] << (32u - s));
    }
    if (count == 32u) {
        return v;
    }
    return v & ((1u << count) - 1u);
}

fn cache_bits_at(offset: u32, bit: u32, count: u32) -> u32 {
    let w = offset + bit / 32u;
    let s = bit % 32u;
    var v = cache[w] >> s;
    if (s + count > 32u) {
        v = v | (cache[w + 1u] << (32u - s));
    }
    if (count == 32u) {
        return v;
    }
    return v & ((1u << count) - 1u);
}


@compute @workgroup_size(64)
fn upload(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x + gid.y * 64u * 1024u;
    if (i >= prm(2u)) {
        return;
    }
    let records = prm(0u);
    var lo = 0u;
    var hi = prm(1u);
    while (hi - lo > 1u) {
        let mid = (lo + hi) / 2u;
        if (data[records + mid * 12u + 11u] <= i) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    let r = records + lo * 12u;
    let k = i - data[r + 11u];
    let rrw = data[r + 5u];
    let p = data[r + 6u] + k;
    let x = (data[r + 3u] + p % rrw) & 0x7FFu;
    let y = (data[r + 4u] + p / rrw) & 0x7FFu;
    let bpp = data[r + 10u] & 0xFFu;
    var v = 0u;
    if ((data[r + 10u] & 0x80000000u) != 0u) {
        v = cache_bits_at(data[r + 8u], data[r + 9u] + k * bpp, bpp);
    } else {
        v = bits_at(data[r + 8u], data[r + 9u] + k * bpp, bpp);
    }
    write_pixel(data[r + 2u], data[r], data[r + 1u], x, y, v);
}

@compute @workgroup_size(64)
fn copy_read(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x + gid.y * 64u * 1024u;
    let w = prm(5u);
    let n = SCALE * SCALE;
    if (i >= w * prm(6u) * n) {
        return;
    }
    let pixel = i / n;
    let x = (prm(3u) + pixel % w) & 0x7FFu;
    let y = (prm(4u) + pixel / w) & 0x7FFu;
    scratch[i] = read_sample(prm(2u), prm(0u), prm(1u), x, y, i % n);
}

@compute @workgroup_size(64)
fn copy_write(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x + gid.y * 64u * 1024u;
    let w = prm(5u);
    let h = prm(6u);
    let n = SCALE * SCALE;
    if (i >= w * h * n) {
        return;
    }
    let dir = prm(7u);
    let k = i % n;
    let x = (i / n) % w;
    let y = (i / n) / w;
    var sx = x;
    var sy = y;
    if ((dir & 1u) != 0u) {
        sx = w - 1u - x;
    }
    if ((dir & 2u) != 0u) {
        sy = h - 1u - y;
    }
    write_sample(prm(2u), prm(0u), prm(1u), (prm(3u) + x) & 0x7FFu, (prm(4u) + y) & 0x7FFu, k, scratch[(sy * w + sx) * n + k]);
}

// A CLUT load replaces whole 16-entry blocks of the 512-entry CLUT and keeps the rest of the state
// before it, so a run of loads is a chain: slot n is slot n - 1 with one load applied. Walking that
// chain in one workgroup made a crowd's 13k loads a frame the longest job on the GPU. Instead the CPU
// records, per load and block, which load of the run wrote the block last (emit_pre); VRAM does not
// change inside a run, so every entry of every slot can be read straight from its source: one
// workgroup per load, thread k filling entries k and k + 256.
const CLUT_RECORD: u32 = 28u;

// A palette's texel out of the data it was sent with (gpu.cpp clut_in_upload). Record word 10: that upload's record, plus one
// (0: the palette is taken from the emulated memory); 11: where in the upload's image the palette begins.
fn sent_texel(m: u32, x: u32, y: u32) -> u32 {
    let r = data[m + 10u] - 1u;
    let begin = data[m + 11u];
    let p = ((begin >> 16u) + y - data[r + 4u]) * data[r + 5u] + (begin & 0xFFFFu) + x - data[r + 3u] - data[r + 6u];
    if ((data[r + 10u] & 0x80000000u) != 0u) {
        return cache_bits_at(data[r + 8u], data[r + 9u] + p * 32u, 32u);
    }
    return bits_at(data[r + 8u], data[r + 9u] + p * 32u, 32u);
}

// Entry e of the CLUT as written by the load whose record is at m (e is in a block that load writes).
fn clut_entry(m: u32, e: u32) -> u32 {
    let cbp = data[m + 2u];
    let cpsm = data[m + 3u];
    let csa = data[m + 5u];
    let sent = data[m + 10u] != 0u;
    if (data[m + 4u] != 0u) {
        let k = (e - csa * 16u) & 511u;
        return read_pixel(cpsm, cbp, data[m + 7u], data[m + 8u] * 16u + k, data[m + 9u]);
    }
    if (data[m + 6u] != 0u) {
        let j = (e & ~0x18u) | ((e & 0x08u) << 1u) | ((e & 0x10u) >> 1u);
        if (sent) {
            return sent_texel(m, j & 15u, j >> 4u);
        }
        return read_pixel(cpsm, cbp, 1u, j & 15u, j >> 4u);
    }
    let k = (e - (csa & 15u) * 16u) & 255u;
    if (sent) {
        return sent_texel(m, k & 7u, k >> 3u);
    }
    return read_pixel(cpsm, cbp, 1u, k & 7u, k >> 3u);
}

@compute @workgroup_size(256)
fn load_clut(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_index) k: u32) {
    let n = wid.y * 1024u + wid.x;
    if (n >= prm(1u)) {
        return;
    }
    let first = prm(0u);
    let r = first + n * CLUT_RECORD;
    let dst = data[r + 1u] * CLUT_ENTRIES;
    let before = data[r] * CLUT_ENTRIES;  // the slot its chain of loads starts from
    for (var half = 0u; half < 2u; half = half + 1u) {
        let e = k + half * 256u;
        let block = e >> 4u;
        let writer = (data[r + 12u + (block >> 1u)] >> ((block & 1u) * 16u)) & 0xFFFFu;
        if (writer == 0xFFFFu) {
            clut[dst + e] = clut[before + e];
        } else {
            clut[dst + e] = clut_entry(first + writer * CLUT_RECORD, e);
        }
    }
}

@compute @workgroup_size(8, 8)
fn display(@builtin(global_invocation_id) gid: vec3<u32>) {
    let w = prm(5u) * SCALE;
    let h = prm(6u) * SCALE;
    if (gid.x >= w || gid.y >= h) {
        return;
    }
    let psm = prm(2u);
    var sy = gid.y;
    if (prm(7u) != 0u) {
        sy = gid.y / 2u;
    }
    var c = read_sample(psm, prm(0u), prm(1u), prm(3u) + gid.x / SCALE, prm(4u) + sy / SCALE, (sy % SCALE) * SCALE + gid.x % SCALE);
    if (psm == PSMCT16 || psm == PSMCT16S) {
        c = ((c & 0x1Fu) << 3u) | ((c & 0x3E0u) << 6u) | ((c & 0x7C00u) << 9u);
    }
    scratch[prm(8u) + gid.y * w + gid.x] = c | 0xFF000000u;
}

// [hw
struct Setup {
    flags: u32,
    fbp: u32,
    fbw: u32,
    fpsm: u32,
    fbmsk: u32,
    zbp: u32,
    zpsm: u32,
    modes: u32,
    aref: u32,
    fix: u32,
    scax0: i32,
    scax1: i32,
    scay0: i32,
    scay1: i32,
    tbp: u32,
    tbw: u32,
    tpsm: u32,
    tw: u32,
    th: u32,
    cpsm: u32,
    csa: u32,
    minu: u32,
    maxu: u32,
    minv: u32,
    maxv: u32,
    ta0: u32,
    ta1: u32,
    fogcol: u32,
    clut: u32,
    zmax: u32,
    dec: u32,
    tf: Fmt,
    ff: Fmt,
    zf: Fmt,
}

const F_IIP: u32 = 1u;
const F_TME: u32 = 2u;
const F_FGE: u32 = 4u;
const F_ABE: u32 = 8u;
const F_FST: u32 = 16u;
const F_ZMSK: u32 = 32u;
const F_ATE: u32 = 64u;
const F_DATE: u32 = 128u;
const F_DATM: u32 = 256u;
const F_ZTE: u32 = 512u;
const F_PABE: u32 = 1024u;
const F_COLCLAMP: u32 = 2048u;
const F_FBA: u32 = 4096u;
const F_TCC: u32 = 8192u;
const F_BILINEAR: u32 = 16384u;
const F_AEM: u32 = 32768u;
const F_SMOOTH: u32 = 65536u;  // not the GS's: a flat picture or letter that would show its square texels

fn load_setup(at: u32) -> Setup {
    var s = setup_fields(at);
    s.tf = fmt_of(s.tpsm, s.tbp, s.tbw);
    s.ff = fmt_of(s.fpsm, s.fbp, s.fbw);
    s.zf = fmt_of(s.zpsm, s.zbp, s.fbw);
    return s;
}

// A setup row without the derived formats (tf, ff, zf): raster fills those in itself.
fn setup_fields(at: u32) -> Setup {
    var s: Setup;
    s.flags = data[at];
    s.fbp = data[at + 1u];
    s.fbw = data[at + 2u];
    s.fpsm = data[at + 3u];
    s.fbmsk = data[at + 4u];
    s.zbp = data[at + 5u];
    s.zpsm = data[at + 6u];
    s.modes = data[at + 7u];
    s.aref = data[at + 8u];
    s.fix = data[at + 9u];
    s.scax0 = i32(data[at + 10u] & 0xFFFFu);
    s.scax1 = i32(data[at + 10u] >> 16u);
    s.scay0 = i32(data[at + 11u] & 0xFFFFu);
    s.scay1 = i32(data[at + 11u] >> 16u);
    s.tbp = data[at + 12u];
    s.tbw = data[at + 13u];
    s.tpsm = data[at + 14u];
    s.tw = data[at + 15u] & 0xFFu;
    s.th = data[at + 15u] >> 8u;
    s.cpsm = data[at + 16u];
    s.csa = data[at + 17u];
    s.minu = data[at + 18u] & 0xFFFFu;
    s.maxu = data[at + 18u] >> 16u;
    s.minv = data[at + 19u] & 0xFFFFu;
    s.maxv = data[at + 19u] >> 16u;
    s.ta0 = data[at + 20u] & 0xFFu;
    s.ta1 = (data[at + 20u] >> 8u) & 0xFFu;
    s.fogcol = data[at + 21u];
    s.clut = data[at + 22u];
    s.zmax = data[at + 23u];
    s.dec = data[at + 24u];
    return s;
}

fn has(s: Setup, f: u32) -> bool {
    return (s.flags & f) != 0u;
}

fn mode(s: Setup, shift: u32, bits: u32) -> u32 {
    return (s.modes >> shift) & ((1u << bits) - 1u);
}

fn clamp255(v: i32) -> i32 {
    return clamp(v, 0, 255);
}

fn expand16(c: u32, s: Setup) -> u32 {
    let r = (c & 0x1Fu) << 3u;
    let g = ((c >> 5u) & 0x1Fu) << 3u;
    let b = ((c >> 10u) & 0x1Fu) << 3u;
    var a = s.ta0;
    if ((c & 0x8000u) != 0u) {
        a = s.ta1;
    } else if (has(s, F_AEM) && (c & 0x7FFFu) == 0u) {
        a = 0u;
    }
    return r | (g << 8u) | (b << 16u) | (a << 24u);
}

fn wrap_coord(v: i32, size: i32, m: u32, mn: u32, mx: u32) -> i32 {
    switch m {
        case 0u {
            return v & (size - 1);
        }
        case 1u {
            return clamp(v, 0, size - 1);
        }
        case 2u {
            return clamp(v, i32(mn), i32(mx));
        }
        default {
            return i32((u32(v) & mn) | mx);
        }
    }
}

fn texel_x(s: Setup, xi: i32) -> u32 {
    return u32(wrap_coord(xi, 1 << s.tw, mode(s, 24u, 2u), s.minu, s.maxu));
}

fn texel_y(s: Setup, yi: i32) -> u32 {
    return u32(wrap_coord(yi, 1 << s.th, mode(s, 26u, 2u), s.minv, s.maxv));
}

// hw]
var<private> snapshot_lo: u32 = 0u;
var<private> snapshot_hi: u32 = 0u;
var<private> snapshot_stride: u32 = 1u;
var<private> snapshot_run: u32 = 1u;

fn load_texel(l: Loc, k: u32) -> u32 {
    if (l.word >= snapshot_lo && l.word < snapshot_hi && (l.word - snapshot_lo) % snapshot_stride < snapshot_run) {
        return (scratch[(l.word - snapshot_lo) * SCALE * SCALE + k] >> l.shift) & l.mask;
    }
    return load_at(l, k);
}

// [hw
fn fetch(s: Setup, xi: i32, yi: i32, k: u32) -> u32 {
    return fetch_at(s, texel_x(s, xi), texel_y(s, yi), k);
}

fn fetch_at(s: Setup, x: u32, y: u32, k: u32) -> u32 {
    if (LEAN != 0u || s.dec != 0xFFFFFFFFu) {
        // Bit 31: the decoded texture holds CLUT indices shared by every palette, four to a word
        // (see plan_decodes and decode).
        if ((s.dec & 0x80000000u) != 0u) {
            let t = (y << s.tw) + x;
            return convert(s, (decoded[(s.dec & 0x7FFFFFFFu) + (t >> 2u)] >> ((t & 3u) * 8u)) & 0xFFu);
        }
        return decoded[s.dec + (y << s.tw) + x];
    }
    return convert(s, load_texel(addr(s.tf, x, y), k));
}

fn convert(s: Setup, raw: u32) -> u32 {
    if (LEAN != 0u) {  // (only CLUT indices come here)
        let eight = s.tpsm == 0x13u || s.tpsm == 0x1Bu;
        let e = clut[s.clut * CLUT_ENTRIES + select(((s.csa & 15u) * 16u + (raw & 15u)) & 511u, raw & 255u, eight)];
        if (s.cpsm == PSMCT32 || s.cpsm == PSMCT24) {
            return e;
        }
        return expand16(e, s);
    }
    switch s.tpsm {
        case 0x00u, 0x30u {
            return raw;
        }
        case 0x01u, 0x31u {
            var a = s.ta0;
            if (has(s, F_AEM) && (raw & 0xFFFFFFu) == 0u) {
                a = 0u;
            }
            return (raw & 0xFFFFFFu) | (a << 24u);
        }
        case 0x02u, 0x0Au, 0x32u, 0x3Au {
            return expand16(raw, s);
        }
        case 0x13u, 0x1Bu {
            let e = clut[s.clut * CLUT_ENTRIES + (raw & 255u)];
            if (s.cpsm == PSMCT32 || s.cpsm == PSMCT24) {
                return e;
            }
            return expand16(e, s);
        }
        case 0x14u, 0x24u, 0x2Cu {
            let e = clut[s.clut * CLUT_ENTRIES + (((s.csa & 15u) * 16u + (raw & 15u)) & 511u)];
            if (s.cpsm == PSMCT32 || s.cpsm == PSMCT24) {
                return e;
            }
            return expand16(e, s);
        }
        default {
            return raw;
        }
    }
}

// A CLUT index of a decoded texture (four to a word): texel t of the texture at word base.
fn packed_index(base: u32, t: u32) -> u32 {
    return (decoded[base + (t >> 2u)] >> ((t & 3u) * 8u)) & 0xFFu;
}

// What a sprite takes from its texture, first and last texel; nothing beyond it is his. (raster sets it)
var<private> smooth_box: vec4<i32> = vec4<i32>(0, 0, -1, -1);
// Pictures are often placed half a texel in, to hit the middle of one with the console's single sample a pixel. Drawn
// larger that cuts half a texel off one side and shows half of a stranger's at the other: this much is taken back.
var<private> smooth_shift: vec2<f32> = vec2<f32>(0.0, 0.0);

// Drawn at half its height, as the menus are: every other row of such art stands out a little at the sides, for a screen
// that shows them in turn. Those need the rounder filter from row to row.
var<private> smooth_rows: bool = false;

// How solid the place is that sample_smooth made, at the edge of what is painted (128: all of it, or not at the edge). Its faint edges are wider than the texels were. A picture
// drawn from front to back would keep what comes behind it away from them, and be left with a black rim: they leave no depth.
var<private> smooth_cover: f32 = 128.0;

fn box_between(low: vec2<f32>, high: vec2<f32>, size: vec2<f32>) -> vec4<i32> {
    smooth_rows = high.y - low.y > size.y * 1.5;
    let part = fract(low);
    let half_in = abs(part - 0.5) < vec2<f32>(0.04) & abs(fract(high) - part) < vec2<f32>(0.04);
    smooth_shift = select(vec2<f32>(0.0), vec2<f32>(0.5), half_in);
    let first = vec2<i32>(floor(low - smooth_shift + 0.05));
    return vec4<i32>(first, max(vec2<i32>(ceil(high - smooth_shift - 0.05)) - 1, first));
}

// A letter or picture drawn many times its size, with round edges instead of steps: each place is a smooth mean of the
// sixteen texels around it.
fn sample_smooth(s: Setup, uin: f32, vin: f32, k: u32) -> u32 {
    let u = uin - smooth_shift.x - 0.5;
    let v = vin - smooth_shift.y - 0.5;
    let x0 = i32(floor(u));
    let y0 = i32(floor(v));
    let f = vec2<f32>(u - f32(x0), v - f32(y0));
    let g = 1.0 - f;
    // Mitchell and Netravali's cubic with B 0.7 and C 0.15: rounder than their own choice, sharper than a B-spline.
    let p = 1.0 + f;
    let q = 1.0 + g;
    let wa = ((-0.2666667 * p + 1.45) * p - 2.6) * p + 1.5333333;
    let wb = (0.8 * f - 1.45) * f * f + 0.7666667;
    let wc = (0.8 * g - 1.45) * g * g + 0.7666667;
    let wd = ((-0.2666667 * q + 1.45) * q - 2.6) * q + 1.5333333;
    let wx = vec4<f32>(wa.x, wb.x, wc.x, wd.x);
    var wy = vec4<f32>(wa.y, wb.y, wc.y, wd.y);
    if (smooth_rows) {  // (the B-spline)
        wy = vec4<f32>(g.y * g.y * g.y, (3.0 * f.y - 6.0) * f.y * f.y + 4.0, (3.0 * g.y - 6.0) * g.y * g.y + 4.0, f.y * f.y * f.y) / 6.0;
    }
    var seen = vec3<f32>(0.0);
    var plain = vec3<f32>(0.0);
    var cover = 0.0;
    var least = 255u;
    var across: vec4<u32>;
    for (var i = 0; i < 4; i = i + 1) {
        across[i] = texel_x(s, clamp(x0 + i - 1, smooth_box.x, smooth_box.z));
    }
    for (var j = 0; j < 4; j = j + 1) {
        let row = texel_y(s, clamp(y0 + j - 1, smooth_box.y, smooth_box.w));
        for (var i = 0; i < 4; i = i + 1) {
            let c = fetch_at(s, across[i], row, k);
            let w = wx[i] * wy[j];
            let a = f32(c >> 24u);
            least = min(least, c >> 24u);
            let rgb = vec3<f32>(f32(c & 0xFFu), f32((c >> 8u) & 0xFFu), f32((c >> 16u) & 0xFFu));
            plain = plain + rgb * w;
            seen = seen + rgb * w * a;
            cover = cover + a * w;
        }
    }
    smooth_cover = select(128.0, cover, least == 0u);
    var rgb = plain;
    if (cover > 0.5) {
        rgb = seen / cover;  // (what is not there has no say in the colour)
    }
    let out = vec4<u32>(clamp(vec4<f32>(rgb, cover) + 0.5, vec4<f32>(0.0), vec4<f32>(255.0)));
    return out.x | (out.y << 8u) | (out.z << 16u) | (out.w << 24u);
}

fn sample(s: Setup, uin: f32, vin: f32, k: u32) -> u32 {
    if (LEAN != 1u && LEAN != 4u && has(s, F_SMOOTH) && smooth_box.z >= smooth_box.x) {
        return sample_smooth(s, uin, vin, k);
    }
    if (!has(s, F_BILINEAR)) {
        return fetch(s, i32(floor(uin)), i32(floor(vin)), k);
    }
    let u = uin - 0.5;
    let v = vin - 0.5;
    let x0 = i32(floor(u));
    let y0 = i32(floor(v));
    let fx = u - f32(x0);
    let fy = v - f32(y0);
    if ((s.dec & 0x80000000u) != 0u && s.dec != 0xFFFFFFFFu) {
        // A paletted texture decoded to CLUT indices (a crowd's): the four texels' places once,
        // their indices, then the palette as convert reads it (CLUT_ENTRIES 512: an 8-bit index
        // is the entry itself, a 4-bit one is offset by CSA).
        let xa = texel_x(s, x0);
        let xb = texel_x(s, x0 + 1);
        let ra = texel_y(s, y0) << s.tw;
        let rb = texel_y(s, y0 + 1) << s.tw;
        let base = s.dec & 0x7FFFFFFFu;
        let eight = s.tpsm == 0x13u || s.tpsm == 0x1Bu;
        let imask = select(15u, 255u, eight);
        let ibase = select((s.csa & 15u) * 16u, 0u, eight);
        let cbase = s.clut * CLUT_ENTRIES;
        var c00 = clut[cbase + ((ibase + (packed_index(base, ra + xa) & imask)) & 511u)];
        var c10 = clut[cbase + ((ibase + (packed_index(base, ra + xb) & imask)) & 511u)];
        var c01 = clut[cbase + ((ibase + (packed_index(base, rb + xa) & imask)) & 511u)];
        var c11 = clut[cbase + ((ibase + (packed_index(base, rb + xb) & imask)) & 511u)];
        if (s.cpsm != PSMCT32 && s.cpsm != PSMCT24) {
            c00 = expand16(c00, s);
            c10 = expand16(c10, s);
            c01 = expand16(c01, s);
            c11 = expand16(c11, s);
        }
        return blend4(c00, c10, c01, c11, fx, fy);
    }
    return blend4(fetch(s, x0, y0, k), fetch(s, x0 + 1, y0, k), fetch(s, x0, y0 + 1, k), fetch(s, x0 + 1, y0 + 1, k), fx, fy);
}

fn blend4(c00: u32, c10: u32, c01: u32, c11: u32, fx: f32, fy: f32) -> u32 {
    var out = 0u;
    for (var ch = 0u; ch < 32u; ch = ch + 8u) {
        let a = f32((c00 >> ch) & 0xFFu);
        let b = f32((c10 >> ch) & 0xFFu);
        let c = f32((c01 >> ch) & 0xFFu);
        let d = f32((c11 >> ch) & 0xFFu);
        let top = a + (b - a) * fx;
        let bottom = c + (d - c) * fx;
        out = out | (u32(clamp(top + (bottom - top) * fy + 0.5, 0.0, 255.0)) << ch);
    }
    return out;
}

// hw]

// Pixel cache: in a batch every primitive draws to the same frame and z buffer (they are part of
// the batch key), and each raster thread owns one sample of its tile, so when the batch's textures
// never read those pages (the CPU checks, raster parameter 9) the thread loads its frame and z value
// once, runs every primitive against these copies and writes them back once at the end, instead of
// an atomic VRAM round trip per covered pixel per primitive.
var<private> pc_on: bool = false;
var<private> pc_fb: u32;
var<private> pc_z: u32;
var<private> pc_fb_dirty: bool = false;
var<private> pc_z_dirty: bool = false;
// The thread's frame and z locations: the frame and z buffers are part of the batch key, so every
// primitive a raster thread draws writes the same two places (raster sets these once).
var<private> th_fl: Loc;
var<private> th_zl: Loc;
// Finer depth (gpu.cpp): the thread's word of it in scratch, plus one (0: this batch has none), what it
// holds, and a triangle's own depth in sixteenths (the top bit: it has one).
var<private> zf_at: u32 = 0u;
var<private> zf_old: u32;
var<private> zf_dirty: bool = false;
var<private> zf_new: u32 = 0u;

fn fb_load(l: Loc, k: u32) -> u32 {
    if (LEAN != 0u || pc_on) {
        return pc_fb;
    }
    return load_at(l, k);
}

fn fb_store(l: Loc, k: u32, value: u32) {
    if (LEAN != 0u || pc_on) {
        pc_fb = value & l.mask;
        pc_fb_dirty = true;
        return;
    }
    store(l, k, value);
}

fn z_load(l: Loc, k: u32) -> u32 {
    if (LEAN != 0u || pc_on) {
        return pc_z;
    }
    return load_at(l, k);
}

fn z_store(l: Loc, k: u32, value: u32) {
    if (LEAN != 0u || pc_on) {
        pc_z = value & l.mask;
        pc_z_dirty = true;
        return;
    }
    store(l, k, value);
}

fn read_frame(s: Setup, l: Loc, k: u32) -> u32 {
    let raw = fb_load(l, k);
    if (LEAN != 0u) {
        return raw;
    }
    switch s.fpsm {
        case 0x01u {
            return raw | 0x80000000u;
        }
        case 0x02u, 0x0Au {
            var a = 0u;
            if ((raw & 0x8000u) != 0u) {
                a = 0x80000000u;
            }
            return ((raw & 0x1Fu) << 3u) | (((raw >> 5u) & 0x1Fu) << 11u) | (((raw >> 10u) & 0x1Fu) << 19u) | a;
        }
        default {
            return raw;
        }
    }
}

fn pack16(v: u32) -> u32 {
    var a = 0u;
    if ((v & 0x80000000u) != 0u) {
        a = 0x8000u;
    }
    return ((v >> 3u) & 0x1Fu) | (((v >> 11u) & 0x1Fu) << 5u) | (((v >> 19u) & 0x1Fu) << 10u) | a;
}

fn write_frame(s: Setup, l: Loc, k: u32, c: u32, mask: u32) {
    if (LEAN != 0u) {
        fb_store(l, k, (c & ~mask) | (pc_fb & mask));
        return;
    }
    switch s.fpsm {
        case 0x02u, 0x0Au {
            let old = fb_load(l, k);
            var m16 = pack16(mask);
            if ((mask & 0x80000000u) != 0u) {
                m16 = m16 | 0x8000u;
            }
            fb_store(l, k, (pack16(c) & ~m16) | (old & m16));
        }
        case 0x01u {
            if (pc_on) {
                // The cached value is the low 24 bits; the top byte is never written here.
                let m = mask | 0xFF000000u;
                fb_store(l, k, (c & ~m) | (pc_fb & m));
                return;
            }
            let l32 = Loc(l.word, 0u, 0xFFFFFFFFu);
            let old = load_at(l32, k);
            let m = mask | 0xFF000000u;
            store(l32, k, (c & ~m) | (old & m));
        }
        default {
            var v = c;
            if (mask != 0u) {
                let old = fb_load(l, k);
                v = (c & ~mask) | (old & mask);
            }
            fb_store(l, k, v);
        }
    }
}

struct Attr {
    r: f32,
    g: f32,
    b: f32,
    a: f32,
    s: f32,
    t: f32,
    q: f32,
    f: f32,
    z: u32,
}

// GROUND DETAIL (hw.wgsl has the same for what the triangle hardware draws): how s, t and q of the triangle change from
// one sample to the next, across and down, and how many places of the texture are taken together at most (0: one).
var<private> tex_across: vec3<f32>;
var<private> tex_down: vec3<f32>;
var<private> tex_places: f32;

fn sample_wide(s: Setup, u: f32, v: f32, q: f32, k: u32) -> u32 {
    let t = sample(s, u, v, k);
    let size = vec2<f32>(f32(1u << s.tw), f32(1u << s.th));
    let here = vec2<f32>(u, v) / size;
    var long_way = (tex_across.xy - here * tex_across.z) / q * size;
    var short_way = (tex_down.xy - here * tex_down.z) / q * size;
    if (dot(long_way, long_way) < dot(short_way, short_way)) {
        let other = long_way;
        long_way = short_way;
        short_way = other;
    }
    let covers = length(long_way);
    let n = clamp(ceil(covers), 1.0, tex_places);
    if (n <= 1.0 || covers > 4096.0) {
        return t;
    }
    let across = select(vec2<f32>(0.0), short_way, dot(short_way, short_way) > 1.0);
    var sum = vec4<f32>(0.0);
    for (var i = 0.0; i < n; i = i + 1.0) {
        let at = vec2<f32>(u, v) + long_way * ((i + 0.5) / n - 0.5) + across * (fract(i * 0.618034 + 0.5) - 0.5);
        let c = sample(s, at.x, at.y, k);
        sum = sum + vec4<f32>(f32(c & 0xFFu), f32((c >> 8u) & 0xFFu), f32((c >> 16u) & 0xFFu), f32(c >> 24u));
    }
    let mean = vec4<u32>(sum / n + 0.5);
    return mean.x | (mean.y << 8u) | (mean.z << 16u) | (select(mean.w, t >> 24u, has(s, F_ATE)) << 24u);  // (what has holes keeps their edges)
}

// The pixel the sample is kept at. Under the upscaler it is drawn for another, and a sample or two to the right of the picture or
// below it would count as inside: what is kept there is the other frame, or the z buffer.
var<private> kept: vec2<i32>;

fn plot(s: Setup, x: i32, y: i32, k: u32, at: Attr) {
    if (x < s.scax0 || x > s.scax1 || y < s.scay0 || y > s.scay1 || kept.x > s.scax1 || kept.y > s.scay1) {
        return;
    }
    let scanmsk = mode(s, 28u, 2u);
    if (LEAN == 0u && scanmsk == 2u && (y & 1) == 0) {
        return;
    }
    if (LEAN == 0u && scanmsk == 3u && (y & 1) != 0) {
        return;
    }
    let z = min(at.z, s.zmax);
    let fl = th_fl;
    var zl = Loc(0u, 0u, 0u);

    var dst = 0u;
    var have_dst = false;
    if (LEAN == 0u && has(s, F_DATE)) {
        dst = read_frame(s, fl, k);
        have_dst = true;
        if (((dst & 0x80000000u) != 0u) != has(s, F_DATM)) {
            return;
        }
    }

    let zte = has(s, F_ZTE);
    if (zte) {
        let ztst = mode(s, 8u, 2u);
        if (ztst == 0u) {
            return;
        }
        zl = th_zl;
        if (ztst != 1u && RASTER_TEST != 5u) {
            let old = z_load(zl, k) & s.zmax;
            if (zf_new != 0u && z == old && (zf_old >> 4u) == old) {
                // The same step: the sixteenths tell which is in front.
                let fine = zf_new & 0x7FFFFFFFu;
                if ((ztst == 2u && fine < zf_old) || (ztst == 3u && fine <= zf_old)) {
                    return;
                }
            } else if ((ztst == 2u && z < old) || (ztst == 3u && z <= old)) {
                return;
            }
        }
    }

    var r = i32(at.r);
    var g = i32(at.g);
    var b = i32(at.b);
    var a = i32(at.a);
    if (has(s, F_TME)) {
        var u: f32;
        var v: f32;
        if (has(s, F_FST)) {
            u = at.s / 16.0;
            v = at.t / 16.0;
        } else {
            var q = at.q;
            if (q == 0.0) {
                q = 1.0;
            }
            u = at.s / q * f32(1u << s.tw);
            v = at.t / q * f32(1u << s.th);
        }
        var t = 0x80808080u;
        if (RASTER_TEST != 3u) {
            if (LEAN == 0u && tex_places > 1.0 && !has(s, F_FST) && has(s, F_BILINEAR) && at.q != 0.0) {
                t = sample_wide(s, u, v, at.q, k);
            } else {
                t = sample(s, u, v, k);
            }
        }
        let tr = i32(t & 0xFFu);
        let tg = i32((t >> 8u) & 0xFFu);
        let tb = i32((t >> 16u) & 0xFFu);
        let ta = i32(t >> 24u);
        let tcc = has(s, F_TCC);
        switch mode(s, 20u, 2u) {
            case 0u {
                r = clamp255((tr * r) >> 7u);
                g = clamp255((tg * g) >> 7u);
                b = clamp255((tb * b) >> 7u);
                if (tcc) {
                    a = clamp255((ta * a) >> 7u);
                }
            }
            case 1u {
                r = tr;
                g = tg;
                b = tb;
                if (tcc) {
                    a = ta;
                }
            }
            case 2u {
                r = clamp255(((tr * r) >> 7u) + a);
                g = clamp255(((tg * g) >> 7u) + a);
                b = clamp255(((tb * b) >> 7u) + a);
                if (tcc) {
                    a = clamp255(ta + a);
                }
            }
            default {
                r = clamp255(((tr * r) >> 7u) + a);
                g = clamp255(((tg * g) >> 7u) + a);
                b = clamp255(((tb * b) >> 7u) + a);
                if (tcc) {
                    a = ta;
                }
            }
        }
    }
    if (has(s, F_FGE)) {
        let f = i32(at.f);
        let fr = i32(s.fogcol & 0xFFu);
        let fg = i32((s.fogcol >> 8u) & 0xFFu);
        let fb = i32((s.fogcol >> 16u) & 0xFFu);
        r = (f * r + (255 - f) * fr) >> 8u;
        g = (f * g + (255 - f) * fg) >> 8u;
        b = (f * b + (255 - f) * fb) >> 8u;
    }

    var write_fb = true;
    var write_z = !has(s, F_ZMSK);
    var write_alpha = true;
    if (has(s, F_ATE)) {
        let av = u32(a);
        var ok = false;
        switch mode(s, 0u, 3u) {
            case 0u {
                ok = false;
            }
            case 1u {
                ok = true;
            }
            case 2u {
                ok = av < s.aref;
            }
            case 3u {
                ok = av <= s.aref;
            }
            case 4u {
                ok = av == s.aref;
            }
            case 5u {
                ok = av >= s.aref;
            }
            case 6u {
                ok = av > s.aref;
            }
            default {
                ok = av != s.aref;
            }
        }
        if (!ok) {
            switch mode(s, 4u, 2u) {
                case 0u {
                    return;
                }
                case 1u {
                    write_z = false;
                }
                case 2u {
                    write_fb = false;
                }
                default {
                    write_z = false;
                    write_alpha = false;
                }
            }
        }
    }

    if (LEAN != 1u && LEAN != 4u && smooth_cover < 100.0 && has(s, F_ABE)) {
        write_z = false;
    }

    var alone = true;  // nothing of what was there shows through
    if (write_fb) {
        let colclamp = has(s, F_COLCLAMP);
        if (has(s, F_ABE) && (LEAN != 0u || !has(s, F_PABE) || (a & 0x80) != 0)) {
            if (!have_dst) {
                dst = read_frame(s, fl, k);
            }
            let cd = vec3<i32>(i32(dst & 0xFFu), i32((dst >> 8u) & 0xFFu), i32((dst >> 16u) & 0xFFu));
            let cs = vec3<i32>(r, g, b);
            let ad = i32(dst >> 24u);
            let ba = mode(s, 12u, 2u);
            let bb = mode(s, 14u, 2u);
            let bc = mode(s, 16u, 2u);
            let bd = mode(s, 18u, 2u);
            var cc = i32(s.fix);
            if (bc == 0u) {
                cc = a;
            } else if (bc == 1u) {
                cc = ad;
            }
            var av = vec3<i32>(0);
            var bv = vec3<i32>(0);
            var dv = vec3<i32>(0);
            if (ba == 0u) {
                av = cs;
            } else if (ba == 1u) {
                av = cd;
            }
            if (bb == 0u) {
                bv = cs;
            } else if (bb == 1u) {
                bv = cd;
            }
            if (bd == 0u) {
                dv = cs;
            } else if (bd == 1u) {
                dv = cd;
            }
            alone = (ba != 1u && bb != 1u && bc != 1u && bd != 1u) || (ba == 0u && bb == 1u && bd == 1u && cc == 128);
            var o = (((av - bv) * cc) >> vec3<u32>(7u)) + dv;
            if (colclamp) {
                o = clamp(o, vec3<i32>(0), vec3<i32>(255));
            } else {
                o = o & vec3<i32>(0xFF);
            }
            r = o.x;
            g = o.y;
            b = o.z;
        } else if (!colclamp) {
            r = r & 0xFF;
            g = g & 0xFF;
            b = b & 0xFF;
        }
        var out_a = u32(a & 0xFF);
        if (LEAN == 0u && has(s, F_FBA)) {
            out_a = out_a | 0x80u;
        }
        var mask = s.fbmsk;
        if (!write_alpha) {
            mask = mask | 0xFF000000u;
        }
        covers_all = alone && mask == 0u && write_z && zte;
        if (RASTER_TEST != 4u) {
            write_frame(s, fl, k, u32(r) | (u32(g) << 8u) | (u32(b) << 16u) | (out_a << 24u), mask);
        }
    }
    if (write_z && zte && RASTER_TEST != 4u) {
        z_store(zl, k, z);
        if (zf_at != 0u) {
            zf_old = select(z << 4u, zf_new & 0x7FFFFFFFu, zf_new != 0u);
            zf_dirty = true;
        }
    }
}

// A primitive: a record of PRIM_WORDS and its vertices of VERTEX_WORDS each, which strips share
// (gpu.cpp has the layout). Record word 0: setup row (bits 0-15), kind (16-17), a triangle's
// inclusive edges (18-20), flat colour (21); 1, 2: bounding box; 3: 1 / area; 4: first vertex;
// 5, 6: per kind. Vertex: x, y, z, RGBA, S, T, Q, fog.
const PRIM_WORDS: u32 = 7u;
const VERTEX_WORDS: u32 = 8u;
const PRIM_FLAT: u32 = 0x200000u;
const SETUP_WORDS: u32 = 25u;

fn fat(i: u32) -> f32 {
    return bitcast<f32>(data[i]);
}

// v: a vertex's first word in data.
fn vertex_attr(v: u32) -> vec4<f32> {
    let c = data[v + 3u];
    return vec4<f32>(f32(c & 0xFFu), f32((c >> 8u) & 0xFFu), f32((c >> 16u) & 0xFFu), f32(c >> 24u));
}

fn vertex_tex(v: u32) -> vec4<f32> {
    return vec4<f32>(fat(v + 4u), fat(v + 5u), fat(v + 6u), f32(data[v + 7u] & 0xFFu));
}

fn texel_of(s: Setup, v: u32) -> vec2<f32> {
    let t = vertex_tex(v);
    if (has(s, F_FST)) {
        return t.xy / 16.0;
    }
    return t.xy / select(t.z, 1.0, t.z == 0.0) * vec2<f32>(f32(1u << s.tw), f32(1u << s.th));
}

// The texels of a triangle that is half of a flat picture (the HUD is made of those): the whole picture's. Nothing
// (z < x) for one that leans, or is drawn smaller than its texels.
fn box_of(s: Setup, v0: u32, v1: u32, v2: u32) -> vec4<i32> {
    let a = texel_of(s, v0);
    let b = texel_of(s, v1);
    let c = texel_of(s, v2);
    let low = min(a, min(b, c));
    let high = max(a, max(b, c));
    let p = vec2<f32>(fat(v0), fat(v0 + 1u));
    let q = vec2<f32>(fat(v1), fat(v1 + 1u));
    let r = vec2<f32>(fat(v2), fat(v2 + 1u));
    let size = max(p, max(q, r)) - min(p, min(q, r));
    if (any(high - low > size * (0.95 * f32(SCALE)))) {
        return vec4<i32>(0, 0, -1, -1);
    }
    return box_between(low, high, size);
}

fn z_at(z0: u32, d: f32) -> u32 {
    let step = floor(d);
    if (step >= 0.0) {
        return z0 + u32(min(step, f32(0xFFFFFFFFu - z0)));
    }
    return z0 - u32(min(-step, f32(z0)));
}

fn edge_in(w: f32, inclusive: u32) -> bool {
    return w > 0.0 || (w == 0.0 && inclusive != 0u);
}

// plot() gave the pixel its colour and z outright: whatever was drawn before it there does not matter.
var<private> covers_all: bool;

// The z a triangle has at a pixel, as shade_at() works it out, or NO_Z where the pixel is not in it.
const NO_Z: u32 = 0xFFFFFFFFu;
fn triangle_z(p: u32, head: u32, v0: u32, px: f32, py: f32) -> u32 {
    let v1 = v0 + VERTEX_WORDS;
    let v2 = v1 + VERTEX_WORDS;
    let x0 = fat(v0);
    let y0 = fat(v0 + 1u);
    let x1 = fat(v1);
    let y1 = fat(v1 + 1u);
    let x2 = fat(v2);
    let y2 = fat(v2 + 1u);
    let inv = fat(p + 3u);
    let w0 = ((x1 - px) * (y2 - py) - (x2 - px) * (y1 - py)) * inv;
    let w1 = ((x2 - px) * (y0 - py) - (x0 - px) * (y2 - py)) * inv;
    let c2 = ((x0 - px) * (y1 - py) - (x1 - px) * (y0 - py)) * inv;
    let inclusive = head >> 18u;
    if (!edge_in(w0, inclusive & 1u) || !edge_in(w1, inclusive & 2u) || !edge_in(c2, inclusive & 4u)) {
        return NO_Z;
    }
    let w2 = 1.0 - w0 - w1;
    let e0 = data[v0 + 7u] >> 8u;
    if (zf_at != 0u && (e0 & 0x80u) != 0u) {
        let f0 = f32(e0 & 0xFu);
        let f1 = f32((data[v1 + 7u] >> 8u) & 0xFu);
        let f2 = f32((data[v2 + 7u] >> 8u) & 0xFu);
        let fine = f32(data[v0 + 2u]) * 16.0 + f0 + (fat(p + 5u) * 16.0 + f1 - f0) * w1 + (fat(p + 6u) * 16.0 + f2 - f0) * w2;
        return min(u32(max(fine, 0.0)), 0xFFFFFu) >> 4u;
    }
    return z_at(data[v0 + 2u], fat(p + 5u) * w1 + fat(p + 6u) * w2);
}

// p: the record's first word, head: its word 0, v0: its first vertex's first word.
fn shade_at(p: u32, head: u32, v0: u32, s: Setup, x: i32, y: i32, k: u32, px: f32, py: f32) {
    let kind = (head >> 16u) & 3u;
    let flat = (head & PRIM_FLAT) != 0u;
    let v1 = v0 + VERTEX_WORDS;
    var at: Attr;
    smooth_box = vec4<i32>(0, 0, -1, -1);  // (of the primitive before)
    smooth_cover = 128.0;
    tex_places = 0.0;
    switch kind {
        case 0u {
            let v2 = v1 + VERTEX_WORDS;
            if (LEAN != 1u && LEAN != 4u && SCALE > 1u && has(s, F_SMOOTH) && !has(s, F_BILINEAR)) {
                smooth_box = box_of(s, v0, v1, v2);
            }
            let x0 = fat(v0);
            let y0 = fat(v0 + 1u);
            let x1 = fat(v1);
            let y1 = fat(v1 + 1u);
            let x2 = fat(v2);
            let y2 = fat(v2 + 1u);
            let inv = fat(p + 3u);
            let w0 = ((x1 - px) * (y2 - py) - (x2 - px) * (y1 - py)) * inv;
            let w1 = ((x2 - px) * (y0 - py) - (x0 - px) * (y2 - py)) * inv;
            let c2 = ((x0 - px) * (y1 - py) - (x1 - px) * (y0 - py)) * inv;
            let inclusive = head >> 18u;
            if (!edge_in(w0, inclusive & 1u) || !edge_in(w1, inclusive & 2u) || !edge_in(c2, inclusive & 4u)) {
                return;
            }
            let w2 = 1.0 - w0 - w1;
            let c = vertex_attr(select(v0, v2, flat)) * w0 + vertex_attr(select(v1, v2, flat)) * w1 + vertex_attr(v2) * w2;
            let t = vertex_tex(v0) * w0 + vertex_tex(v1) * w1 + vertex_tex(v2) * w2;
            if (LEAN == 0u && prm(15u) > 1u) {
                let step = inv / select(f32(SCALE), bitcast<f32>(prm(12u)), prm(12u) != 0u);
                let t0 = vertex_tex(v0).xyz;
                let t1 = vertex_tex(v1).xyz;
                let t2 = vertex_tex(v2).xyz;
                tex_across = (t0 * (y1 - y2) + t1 * (y2 - y0) + t2 * (y0 - y1)) * step;
                tex_down = (t0 * (x2 - x1) + t1 * (x0 - x2) + t2 * (x1 - x0)) * step;
                tex_places = f32(prm(15u));
            }
            let e0 = data[v0 + 7u] >> 8u;
            zf_new = 0u;
            if (zf_at != 0u && (e0 & 0x80u) != 0u) {
                let f0 = f32(e0 & 0xFu);
                let f1 = f32((data[v1 + 7u] >> 8u) & 0xFu);
                let f2 = f32((data[v2 + 7u] >> 8u) & 0xFu);
                let fine = f32(data[v0 + 2u]) * 16.0 + f0 + (fat(p + 5u) * 16.0 + f1 - f0) * w1 + (fat(p + 6u) * 16.0 + f2 - f0) * w2;
                let z = min(u32(max(fine, 0.0)), 0xFFFFFu);
                zf_new = z | 0x80000000u;
                at = Attr(c.x, c.y, c.z, c.w, t.x, t.y, t.z, t.w, z >> 4u);
                break;
            }
            at = Attr(c.x, c.y, c.z, c.w, t.x, t.y, t.z, t.w, z_at(data[v0 + 2u], fat(p + 5u) * w1 + fat(p + 6u) * w2));
        }
        case 1u {
            zf_new = 0u;
            let x0 = fat(v0);
            let y0 = fat(v0 + 1u);
            let dx = fat(p + 5u);
            let dy = fat(p + 6u);
            if (!has(s, F_TME) && !has(s, F_FGE)) {
                // Untextured, no fog: plot reads only the colour and z, so the texture coordinates
                // (two divisions and two vertex reads a pixel) are skipped. The commonest case is
                // the frame's clear, a sprite over every tile: half of a crowd batch's time.
                if (SCALE > 1u && (f32(x) < min(x0, x0 + dx) || f32(x) >= max(x0, x0 + dx) || f32(y) < min(y0, y0 + dy) || f32(y) >= max(y0, y0 + dy))) {
                    return;
                }
                let c = vertex_attr(v1);
                at = Attr(c.x, c.y, c.z, c.w, 0.0, 0.0, 0.0, 0.0, data[v1 + 2u]);
                break;
            }
            let a = vertex_tex(v0);
            let b = vertex_tex(v1);
            var du = b.x - a.x;
            var dv = b.y - a.y;
            if (has(s, F_FST)) {
                du = du / 16.0;
                dv = dv / 16.0;
            } else {
                var q = b.z;
                if (q == 0.0) {
                    q = 1.0;
                }
                du = du / q * f32(1u << s.tw);
                dv = dv / q * f32(1u << s.th);
            }
            // Only where a texel is wider than a pixel: smaller, it would lose what little there is.
            let smooth_it = LEAN != 1u && LEAN != 4u && SCALE > 1u && has(s, F_SMOOTH) && abs(du) <= abs(dx) * 0.95 * f32(SCALE) && abs(dv) <= abs(dy) * 0.95 * f32(SCALE);
            if (smooth_it) {
                var start = vec2<f32>(a.x, a.y);
                if (has(s, F_FST)) {
                    start = start / 16.0;
                } else {
                    let q = select(b.z, 1.0, b.z == 0.0);
                    start = start / q * vec2<f32>(f32(1u << s.tw), f32(1u << s.th));
                }
                let stop = start + vec2<f32>(du, dv);
                smooth_box = box_between(min(start, stop), max(start, stop), abs(vec2<f32>(dx, dy)));
            }
            var ux = px;
            var uy = py;
            let direct = s.tpsm == 0x00u || s.tpsm == 0x01u || s.tpsm == 0x02u || s.tpsm == 0x0Au || s.tpsm >= 0x30u;
            let point = has(s, F_TME) && (!has(s, F_BILINEAR) || direct) && !smooth_it;
            if (point && abs(du) >= abs(dx) * 0.999) {
                ux = f32(x);
            }
            if (point && abs(dv) >= abs(dy) * 0.999) {
                uy = f32(y);
            }
            let cx = f32(x);
            let cy = f32(y);
            if (SCALE > 1u && (cx < min(x0, x0 + dx) || cx >= max(x0, x0 + dx) || cy < min(y0, y0 + dy) || cy >= max(y0, y0 + dy))) {
                return;
            }
            var tx = 0.0;
            var ty = 0.0;
            if (dx != 0.0) {
                tx = (ux - x0) / dx;
            }
            if (dy != 0.0) {
                ty = (uy - y0) / dy;
            }
            let c = vertex_attr(v1);
            at = Attr(c.x, c.y, c.z, c.w, a.x + (b.x - a.x) * tx, a.y + (b.y - a.y) * ty, b.z, b.w, data[v1 + 2u]);
        }
        case 2u {
            if (LEAN != 0u) {
                return;
            }
            zf_new = 0u;
            let x0 = fat(v0);
            let y0 = fat(v0 + 1u);
            let x1 = fat(v1);
            let y1 = fat(v1 + 1u);
            let steps = i32(data[p + 5u]);
            let count = max(steps, 1);
            var guess = 0;
            if (abs(x1 - x0) >= abs(y1 - y0)) {
                if (x1 != x0) {
                    guess = i32(round((px - x0) / (x1 - x0) * f32(steps)));
                }
            } else {
                guess = i32(round((py - y0) / (y1 - y0) * f32(steps)));
            }
            var hit = -1;
            for (var k = guess - 1; k <= guess + 1; k = k + 1) {
                if (k < 0 || k >= count || hit >= 0) {
                    continue;
                }
                var t = 0.0;
                if (steps != 0) {
                    t = f32(k) / f32(steps);
                }
                if (i32(round(x0 + (x1 - x0) * t)) == x && i32(round(y0 + (y1 - y0) * t)) == y) {
                    hit = k;
                }
            }
            if (hit < 0) {
                return;
            }
            var t = 0.0;
            if (steps != 0) {
                t = f32(hit) / f32(steps);
            }
            let c = vertex_attr(select(v0, v1, flat)) * (1.0 - t) + vertex_attr(v1) * t;
            let tex = vertex_tex(v0) * (1.0 - t) + vertex_tex(v1) * t;
            at = Attr(c.x, c.y, c.z, c.w, tex.x, tex.y, tex.z, tex.w, z_at(data[v0 + 2u], fat(p + 6u) * t));
        }
        default {
            if (LEAN != 0u) {
                return;
            }
            zf_new = 0u;
            if (x != i32(data[p + 5u]) || y != i32(data[p + 6u])) {
                return;
            }
            let c = vertex_attr(v0);
            let t = vertex_tex(v0);
            at = Attr(c.x, c.y, c.z, c.w, t.x, t.y, t.z, t.w, data[v0 + 2u]);
        }
    }
    if (RASTER_TEST == 2u) {
        return;
    }
    plot(s, x, y, k, at);
}

// Textures to unpack, one after the other. prm: 0 their records, 1 how many, 2 steps for all of them. A record: setup, first word
// of decoded, texels (the top bit: CLUT indices, which go four to a word, texel 4i + b in byte b of word i, and the palette is
// applied when sampling, fetch), steps before it, and the upload's record plus one when the texture is as it was sent (0: it is
// taken from the emulated memory).
fn texel_sent(r: u32, t: u32, across: u32) -> u32 {
    let u = data[r + 4u] - 1u;
    let bpp = data[u + 10u] & 0xFFu;
    let p = (t / across) * data[u + 5u] + t % across;
    if ((data[u + 10u] & 0x80000000u) != 0u) {
        return cache_bits_at(data[u + 8u], data[u + 9u] + p * bpp, bpp);
    }
    return bits_at(data[u + 8u], data[u + 9u] + p * bpp, bpp);
}

fn texel_kept(r: u32, t: u32, s: Setup) -> u32 {
    if (data[r + 4u] != 0u) {
        return texel_sent(r, t, 1u << s.tw);
    }
    return load_at(addr(s.tf, t & ((1u << s.tw) - 1u), t >> s.tw), 0u);
}

@compute @workgroup_size(64)
fn decode(@builtin(global_invocation_id) gid: vec3<u32>) {
    let step = gid.x + gid.y * 64u * 1024u;
    if (step >= prm(2u)) {
        return;
    }
    var lo = 0u;
    var hi = prm(1u);
    while (hi - lo > 1u) {
        let mid = (lo + hi) / 2u;
        if (data[prm(0u) + mid * 5u + 3u] <= step) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    let r = prm(0u) + lo * 5u;
    let i = step - data[r + 3u];
    let texels = data[r + 2u] & 0x7FFFFFFFu;
    if ((data[r + 2u] & 0x80000000u) != 0u) {
        if (i >= (texels + 3u) / 4u) {
            return;
        }
        let s = load_setup(data[r]);
        var v = 0u;
        for (var b = 0u; b < 4u; b = b + 1u) {
            let t = i * 4u + b;
            if (t < texels) {
                v = v | ((texel_kept(r, t, s) & 0xFFu) << (b * 8u));
            }
        }
        decoded[data[r + 1u] + i] = v;
        return;
    }
    if (i >= texels) {
        return;
    }
    let s = load_setup(data[r]);
    decoded[data[r + 1u] + i] = convert(s, texel_kept(r, i, s));
}

@compute @workgroup_size(64)
fn snapshot(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x + gid.y * 64u * 1024u;
    if (i >= prm(1u)) {
        return;
    }
    let run = prm(3u) * SCALE * SCALE;
    let at = (i / run) * prm(2u) * SCALE * SCALE + i % run;
    scratch[at] = atomicLoad(&vram[prm(0u) * SCALE * SCALE + at]);
}

@compute @workgroup_size(64)
fn resolve(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = prm(0u) + gid.x + gid.y * 64u * 1024u;
    if (i >= 1048576u) {
        return;
    }
    scratch[i] = atomicLoad(&vram[i * SCALE * SCALE]);
}

// After a hardware batch (hw.wgsl): its frame and z textures back into the emulated memory, the batch's
// box only. Parameters: 2 the setups (the first has the frame and z buffer), 5 what a z of 1.0 stands
// for, 6 the box's first sample (x | y << 16), 7 its size likewise, 8 whether z was written, 15 how many of the
// depth's samples make one of the picture's (0: one), after the upscaler.
@group(1) @binding(0) var hw_color: texture_2d<f32>;
@group(1) @binding(1) var hw_depth: texture_depth_2d;

@compute @workgroup_size(8, 8)
fn hw_store(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (gid.x >= (prm(7u) & 0xFFFFu) || gid.y >= (prm(7u) >> 16u)) {
        return;
    }
    let sx = (prm(6u) & 0xFFFFu) + gid.x;
    let sy = (prm(6u) >> 16u) + gid.y;
    let s = setup_fields(prm(2u));
    let k = (sy % SCALE) * SCALE + sx % SCALE;
    store(addr(fmt_of(s.fpsm, s.fbp, s.fbw), sx / SCALE, sy / SCALE), k, pack4x8unorm(textureLoad(hw_color, vec2<u32>(sx, sy), 0)));
    if (prm(8u) != 0u) {
        var at = vec2<u32>(sx, sy);
        if (prm(15u) != 0u) {
            at = vec2<u32>(vec2<f32>(at) * bitcast<f32>(prm(15u)));
        }
        store(addr(fmt_of(s.zpsm, s.zbp, s.fbw), sx / SCALE, sy / SCALE), k, u32(textureLoad(hw_depth, at, 0) * f32(prm(5u)) + 0.5));
    }
}

// FRAME RATE (gpu.cpp tween_mend): a moment on the way to a picture may show a strip at the picture's end that is beyond it by the
// time the game drew it, and of which it had nothing. The picture before, in the other frame, still showed that: where nothing was
// drawn the strip is taken from there.
// 2: the setup, 6 and 7: the view, 8: the strips to the left and right, 9: above and below, in samples; 10: the other frame,
// 11: samples a dot, 12 and 13: XYOFFSET, 14 and 15: a depth is the first and the second over w; 16-31: from a place now to the one then.
@compute @workgroup_size(8, 8)
fn mend(@builtin(global_invocation_id) gid: vec3<u32>) {
    let size = vec2<i32>(i32(prm(7u) & 0xFFFFu), i32(prm(7u) >> 16u));
    let at = vec2<i32>(gid.xy);
    if (any(at >= size)) {
        return;
    }
    let inner = clamp(at, vec2<i32>(i32(prm(8u) & 0xFFFFu), i32(prm(9u) & 0xFFFFu)), size - 1 - vec2<i32>(i32(prm(8u) >> 16u), i32(prm(9u) >> 16u)));
    if (all(inner == at)) {
        return;
    }
    let origin = vec2<i32>(i32(prm(6u) & 0xFFFFu), i32(prm(6u) >> 16u));
    let to = vec2<u32>(at + origin);
    let s = setup_fields(prm(2u));
    let zf = fmt_of(s.zpsm, s.zbp, s.fbw);
    let k = (to.y % SCALE) * SCALE + to.x % SCALE;
    if (load_at(addr(zf, to.x / SCALE, to.y / SCALE), k) != 0u) {
        return;
    }
    // As far away as what is next to it.
    let beside = vec2<u32>(inner + origin);
    let z = max(f32(load_at(addr(zf, beside.x / SCALE, beside.y / SCALE), (beside.y % SCALE) * SCALE + beside.x % SCALE)), bitcast<f32>(prm(14u)) + 0.5);
    let w = bitcast<f32>(prm(15u)) / (z - bitcast<f32>(prm(14u)));
    let samples = bitcast<f32>(prm(11u));
    let offset = vec2<f32>(bitcast<f32>(prm(12u)), bitcast<f32>(prm(13u)));
    let p = vec4<f32>((vec2<f32>(to) / samples + offset) * w, z * w, w);
    let q = bitcast<vec4<f32>>(params.v[4]) * p.x + bitcast<vec4<f32>>(params.v[5]) * p.y + bitcast<vec4<f32>>(params.v[6]) * p.z + bitcast<vec4<f32>>(params.v[7]) * p.w;
    if (q.w <= 0.0) {
        return;
    }
    let low = vec2<f32>(origin) / samples;
    let then = clamp(q.xy / q.w - offset, low, low + vec2<f32>(size) / samples - 1.0 / f32(SCALE)) * f32(SCALE);
    let from_ = vec2<u32>(then);
    let was = load_at(addr(fmt_of(s.fpsm, prm(10u), s.fbw), from_.x / SCALE, from_.y / SCALE), (from_.y % SCALE) * SCALE + from_.x % SCALE);
    store(addr(fmt_of(s.fpsm, s.fbp, s.fbw), to.x / SCALE, to.y / SCALE), k, was);
}

// The tile's primitive list is read 256 entries at a time into workgroup memory (one entry per
// thread, in parallel), so the per-primitive loop below no longer waits on a chain of dependent
// global loads (list entry -> record -> bounds) for every primitive: in a dense crowd a hot tile has
// thousands of primitives and that latency, not the shading, set the length of the dispatch.
var<workgroup> wg_prim: array<u32, 256>;
var<workgroup> wg_head: array<u32, 256>;
var<workgroup> wg_lo: array<u32, 256>;
var<workgroup> wg_hi: array<u32, 256>;
var<workgroup> wg_vertex: array<u32, 256>;

@compute @workgroup_size(16, 16)
fn raster(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_id) lid: vec3<u32>) {
    let index = wid.x + wid.y * 1024u;
    if (index >= prm(3u)) {
        return;
    }
    let tile = prm(0u) + index * 2u;
    let origin = data[tile];
    let sx = (origin & 0xFFFFu) * 16u + lid.x;
    let sy = (origin >> 16u) * 16u + lid.y;
    let x = i32(sx / SCALE);
    let y = i32(sy / SCALE);
    let k = (sy % SCALE) * SCALE + sx % SCALE;
    var px = f32(x) + f32(sx % SCALE) / f32(SCALE);
    var py = f32(y) + f32(sy % SCALE) / f32(SCALE);
    // Under the upscaler the battle is drawn smaller into the frame's corner, and a part of a sample aside
    // (gpu.cpp ViewMap): what the primitives see (vx, vy, px, py) is then not where the sample is kept (x, y, k).
    // 12: samples a pixel, 13 and 14: how far aside.
    var vx = x;
    var vy = y;
    if (prm(12u) != 0u) {
        px = max(f32(sx) / bitcast<f32>(prm(12u)) + bitcast<f32>(prm(13u)), 0.0);
        py = max(f32(sy) / bitcast<f32>(prm(12u)) + bitcast<f32>(prm(14u)), 0.0);
        vx = i32(px);
        vy = i32(py);
    }
    kept = vec2<i32>(x, y);
    let first = data[tile + 1u];
    var count = data[tile + 3u] - first;
    if (LIST_CAP != 0u) {
        count = min(count, LIST_CAP);
    }
    let lists = prm(4u);
    let prims = prm(1u);
    let setups = prm(2u);
    let verts = prm(10u);
    snapshot_lo = prm(5u);
    snapshot_hi = prm(6u);
    snapshot_stride = max(prm(7u), 1u);
    snapshot_run = prm(8u);
    let flat = lid.y * 16u + lid.x;
    // Every setup of a batch has the same frame and z buffer (the batch key): their formats and
    // this thread's place in them are worked out once here, not for each setup and primitive.
    // Row 0 itself is the first setup the walk needs (rows are made in draw order).
    let s0 = load_setup(setups);
    var s = s0;
    var last_setup = 0u;
    let batch_ff = s0.ff;
    let batch_zf = s0.zf;
    th_fl = addr(batch_ff, u32(x), u32(y));
    th_zl = addr(batch_zf, u32(x), u32(y));
    let pc_fl = th_fl;
    let pc_zl = th_zl;
    if (prm(11u) != 0u && x < 640 && y < 256) {
        zf_at = prm(11u) + (u32(y) * 640u + u32(x)) * SCALE * SCALE + k + 1u;
    }
    if (LEAN == 3u) {
        let h = data[lists + (first >> 1u)] >> ((first & 1u) * 16u);
        let p = prims + (h & 0xFFFFu) * PRIM_WORDS;
        let v0 = verts + data[p + 4u] * VERTEX_WORDS;
        let x0 = fat(v0);
        let y0 = fat(v0 + 1u);
        let x1 = x0 + fat(p + 5u);
        let y1 = y0 + fat(p + 6u);
        let lo = data[p + 1u];
        let hi = data[p + 2u];
        if (count == 0u || vx < i32(lo & 0xFFFFu) || vy < i32(lo >> 16u) || vx > i32(hi & 0xFFFFu) || vy > i32(hi >> 16u)
            || vx < s0.scax0 || vx > s0.scax1 || vy < s0.scay0 || vy > s0.scay1 || x > s0.scax1 || y > s0.scay1
            || (SCALE > 1u && (f32(vx) < min(x0, x1) || f32(vx) >= max(x0, x1) || f32(vy) < min(y0, y1) || f32(vy) >= max(y0, y1)))) {
            return;
        }
        let z = min(data[v0 + VERTEX_WORDS + 2u], s0.zmax);
        store(pc_fl, k, data[v0 + VERTEX_WORDS + 3u]);
        store(pc_zl, k, z & pc_zl.mask);
        if (zf_at != 0u) {
            scratch[zf_at - 1u] = z << 4u;
        }
        return;
    }
    if (LEAN != 0u || prm(9u) != 0u) {
        pc_fb = load_at(pc_fl, k);
        pc_z = load_at(pc_zl, k);
        pc_on = true;
    }
    if (zf_at != 0u) {
        zf_old = scratch[zf_at - 1u];
    }
    for (var base = 0u; base < count; base = base + 256u) {
        let n = min(256u, count - base);
        if (flat < n) {
            let h = first + base + flat;
            let p = prims + ((data[lists + (h >> 1u)] >> ((h & 1u) * 16u)) & 0xFFFFu) * PRIM_WORDS;
            wg_prim[flat] = p;
            wg_head[flat] = data[p];
            wg_lo[flat] = data[p + 1u];
            wg_hi[flat] = data[p + 2u];
            wg_vertex[flat] = verts + data[p + 4u] * VERTEX_WORDS;
        }
        workgroupBarrier();
        // A field is painted from the back: the sky, what is far off, the ground, the walls, three or four times over, and a
        // texture's texels are what a pixel costs. So first, without them, the last triangle that is in front of everything
        // before it, whatever that may turn out to be. If it fills the pixel outright, the walk begins with it. If not (a hole
        // in it, or glass), all is put back and the walk begins at the beginning.
        var begin = 0u;
        if (LEAN == 4u) {
            var bound = pc_z & s0.zmax;
            var front = 0u;
            var row = NO_Z;
            var whole = false;
            var writes_z = false;
            for (var j = 0u; j < n; j = j + 1u) {
                let lo = wg_lo[j];
                let hi = wg_hi[j];
                if (vx < i32(lo & 0xFFFFu) || vy < i32(lo >> 16u) || vx > i32(hi & 0xFFFFu) || vy > i32(hi >> 16u)) {
                    continue;
                }
                let head = wg_head[j];
                if ((head & 0xFFFFu) != row) {
                    row = head & 0xFFFFu;
                    let at = setups + row * SETUP_WORDS;
                    let flags = data[at];
                    let modes = data[at + 7u];
                    let never = (flags & F_ATE) != 0u && (modes & 7u) == 0u;
                    let across = data[at + 10u];
                    let down = data[at + 11u];
                    let within = vx >= i32(across & 0xFFFFu) && vx <= i32(across >> 16u) && vy >= i32(down & 0xFFFFu) && vy <= i32(down >> 16u) && x <= i32(across >> 16u) && y <= i32(down >> 16u);
                    writes_z = within && (flags & (F_ZTE | F_ZMSK)) == F_ZTE && ((modes >> 8u) & 3u) != 0u && !(never && ((modes >> 4u) & 3u) != 2u);
                    whole = writes_z && !never && (flags & F_DATE) == 0u && ((modes >> 28u) & 3u) == 0u && data[at + 4u] == 0u;
                }
                if (!writes_z) {
                    continue;
                }
                if (((head >> 16u) & 3u) != 0u) {
                    bound = NO_Z;  // (not a triangle: nothing after it is in front for certain)
                    continue;
                }
                let found = triangle_z(wg_prim[j], head, wg_vertex[j], px, py);
                if (found != NO_Z) {
                    let z = min(found, s0.zmax);
                    if (z > bound) {
                        bound = z;
                        front = select(front, j, whole);
                    }
                }
            }
            if (front > 0u) {
                let was_fb = pc_fb;
                let was_z = pc_z;
                let was_fb_dirty = pc_fb_dirty;
                let was_z_dirty = pc_z_dirty;
                let was_fine = zf_old;
                let was_fine_dirty = zf_dirty;
                let head = wg_head[front];
                last_setup = head & 0xFFFFu;
                s = setup_fields(setups + last_setup * SETUP_WORDS);
                s.ff = batch_ff;
                s.zf = batch_zf;
                if (LEAN == 0u && has(s, F_TME) && s.dec == 0xFFFFFFFFu) {
                    s.tf = fmt_of(s.tpsm, s.tbp, s.tbw);
                }
                covers_all = false;
                shade_at(wg_prim[front], head, wg_vertex[front], s, vx, vy, k, px, py);
                if (covers_all) {
                    begin = front + 1u;
                } else {
                    pc_fb = was_fb;
                    pc_z = was_z;
                    pc_fb_dirty = was_fb_dirty;
                    pc_z_dirty = was_z_dirty;
                    zf_old = was_fine;
                    zf_dirty = was_fine_dirty;
                }
            }
        }
        for (var j = begin; j < n; j = j + 1u) {
            let lo = wg_lo[j];
            let hi = wg_hi[j];
            if (vx < i32(lo & 0xFFFFu) || vy < i32(lo >> 16u) || vx > i32(hi & 0xFFFFu) || vy > i32(hi >> 16u)) {
                continue;
            }
            let head = wg_head[j];
            let si = head & 0xFFFFu;
            if (si != last_setup) {
                s = setup_fields(setups + si * SETUP_WORDS);
                s.ff = batch_ff;
                s.zf = batch_zf;
                // The texture's format: only the direct read uses it (fetch), not a decoded texture.
                if (LEAN == 0u && has(s, F_TME) && s.dec == 0xFFFFFFFFu) {
                    s.tf = fmt_of(s.tpsm, s.tbp, s.tbw);
                }
                last_setup = si;
            }
            if (RASTER_TEST != 1u) {
                shade_at(wg_prim[j], head, wg_vertex[j], s, vx, vy, k, px, py);
            }
        }
        workgroupBarrier();
    }
    if (pc_fb_dirty) {
        store(pc_fl, k, pc_fb);
    }
    if (pc_z_dirty) {
        store(pc_zl, k, pc_z);
    }
    if (zf_dirty) {
        scratch[zf_at - 1u] = zf_old;
    }
}
