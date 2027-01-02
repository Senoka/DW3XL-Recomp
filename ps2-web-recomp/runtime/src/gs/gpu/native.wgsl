enable dual_source_blending;
// The native way to draw (native.inl): ordinary triangles with ordinary textures into an ordinary picture and depth buffer. None
// of the console's graphics memory is on the card.

struct Params {
    v: array<vec4<u32>, 16>,
}

@group(0) @binding(0) var<uniform> params: Params;
@group(0) @binding(1) var<storage, read> data: array<u32>;
@group(0) @binding(2) var<storage, read> skinned: array<u32>;
// The game's textures, by size (native.inl kNatClasses). A smaller one is laid side by side until it fills its place, so the card
// repeats it by itself.
@group(0) @binding(3) var tex0: texture_2d_array<f32>;
@group(0) @binding(4) var tex1: texture_2d_array<f32>;
@group(0) @binding(5) var tex2: texture_2d_array<f32>;
@group(0) @binding(6) var tex3: texture_2d_array<f32>;
@group(0) @binding(7) var tex4: texture_2d_array<f32>;
@group(0) @binding(8) var tex5: texture_2d_array<f32>;
@group(0) @binding(9) var tex6: texture_2d_array<f32>;
@group(0) @binding(10) var tex7: texture_2d_array<f32>;
@group(0) @binding(11) var soft_sampler: sampler;
@group(0) @binding(12) var hard_sampler: sampler;

override SCALE: u32 = 1u;
// 1: the pixels that leave no depth (an alpha test that says so, and the faint edges of smooth letters); 0: the others.
override SOFT: u32 = 0u;
// 1: flat pictures: the smooth look of letters and menus, and the console's own rows where they are drawn small.
override SMOOTH: u32 = 0u;

const SETUP_WORDS: u32 = 25u;
const VERTEX_WORDS: u32 = 8u;
const SKIN_BASE: u32 = 805306368u;
const SKIN_NEAR: u32 = 134217728u;
const DEPTH_STEPS: f32 = 268435456.0;  // 2^28: the console's 24 bits and the four below them

const F_IIP: u32 = 1u;
const F_TME: u32 = 2u;
const F_FGE: u32 = 4u;
const F_ABE: u32 = 8u;
const F_FST: u32 = 16u;
const F_ATE: u32 = 64u;
const F_TCC: u32 = 8192u;
const F_BILINEAR: u32 = 16384u;
const F_SMOOTH: u32 = 65536u;

// Parameters: 0 vertices, 1 triangles, 2 setups (word offsets in data), 3 the picture's width, 4 its height (samples), 11 places of a
// texture taken together at most (GROUND DETAIL).
fn prm(i: u32) -> u32 {
    return params.v[i / 4u][i % 4u];
}

fn fat(i: u32) -> f32 {
    return bitcast<f32>(data[i]);
}

struct Corner {
    @builtin(position) @invariant at: vec4<f32>,
    @location(0) @interpolate(linear) color: vec4<f32>,
    @location(1) @interpolate(linear) tex: vec4<f32>,
    @location(2) @interpolate(flat) setup: u32,
    @location(3) @interpolate(flat) first: u32,  // the triangle's first vertex in data (0: made by the card)
}

fn corner(x: f32, y: f32, z: u32, c: u32, tex: vec3<f32>, tail: u32, first: u32) -> Corner {
    var px = x * f32(SCALE) + 0.5;
    var py = y * f32(SCALE) + 0.5;
    if (prm(12u) != 0u) {  // under the upscaler: fewer samples, and all of it a part of one aside
        px = (x - bitcast<f32>(prm(13u))) * bitcast<f32>(prm(12u)) + 0.5;
        py = (y - bitcast<f32>(prm(14u))) * bitcast<f32>(prm(12u)) + 0.5;
    }
    var out: Corner;
    out.at = vec4<f32>(px / f32(prm(3u)) * 2.0 - 1.0, 1.0 - py / f32(prm(4u)) * 2.0, f32(z) / DEPTH_STEPS, 1.0);
    out.color = vec4<f32>(f32(c & 0xFFu), f32((c >> 8u) & 0xFFu), f32((c >> 16u) & 0xFFu), f32(c >> 24u));
    out.tex = vec4<f32>(tex, f32(tail & 0xFFu));
    out.setup = prm(2u) + ((tail >> 8u) & 0x7FFFFFu) * SETUP_WORDS;
    out.first = first;
    return out;
}

@vertex
fn vs_tri(@builtin(vertex_index) i: u32) -> Corner {
    if (i >= SKIN_BASE) {
        let v = ((i - SKIN_BASE) & (SKIN_NEAR - 1u)) * VERTEX_WORDS;
        return corner(bitcast<f32>(skinned[v]), bitcast<f32>(skinned[v + 1u]), skinned[v + 2u], skinned[v + 3u],
                      vec3<f32>(bitcast<f32>(skinned[v + 4u]), bitcast<f32>(skinned[v + 5u]), bitcast<f32>(skinned[v + 6u])), skinned[v + 7u], 0u);
    }
    let first = data[prm(1u) + i / 3u];
    let v0 = prm(0u) + first * VERTEX_WORDS;
    let v = v0 + (i % 3u) * VERTEX_WORDS;
    let last = v0 + 2u * VERTEX_WORDS;
    let row = prm(2u) + ((data[v + 7u] >> 8u) & 0x7FFFFFu) * SETUP_WORDS;
    let c = data[select(last, v, (data[row] & F_IIP) != 0u) + 3u];
    return corner(fat(v), fat(v + 1u), data[v + 2u], c, vec3<f32>(fat(v + 4u), fat(v + 5u), fat(v + 6u)), data[v + 7u], v0);
}

// What the setup rows of native.inl hold (nat_setup).
struct Look {
    flags: u32,
    modes: u32,
    aref: u32,
    fix: u32,
    page: u32,          // which of the texture arrays
    layer: u32,
    size: vec2<f32>,    // what 1.0 in S and T stands for
    part: vec2<u32>,    // the size of what is in the layer, over and over
    clamped: u32,       // bit 0: across, 1: down
    low: vec2<f32>,
    high: vec2<f32>,
    fog: vec3<f32>,
}

fn look_of(p: u32) -> Look {
    var l: Look;
    l.flags = data[p];
    l.modes = data[p + 7u];
    l.aref = data[p + 8u];
    l.fix = data[p + 9u];
    l.page = data[p + 12u] & 0xFFu;
    l.layer = data[p + 12u] >> 8u;
    l.part = vec2<u32>(data[p + 13u] & 0xFFFFu, data[p + 13u] >> 16u);
    let size = data[p + 15u];
    l.size = vec2<f32>(f32(1u << (size & 0xFFu)), f32(1u << (size >> 8u)));
    l.low = vec2<f32>(f32(data[p + 18u] & 0xFFFFu), f32(data[p + 19u] & 0xFFFFu));
    l.high = vec2<f32>(f32(data[p + 18u] >> 16u), f32(data[p + 19u] >> 16u));
    l.clamped = data[p + 22u];
    let fog = data[p + 21u];
    l.fog = vec3<f32>(f32(fog & 0xFFu), f32((fog >> 8u) & 0xFFu), f32((fog >> 16u) & 0xFFu));
    return l;
}

fn has(l: Look, f: u32) -> bool {
    return (l.flags & f) != 0u;
}

fn mode(l: Look, at: u32, bits: u32) -> u32 {
    return (l.modes >> at) & ((1u << bits) - 1u);
}

fn page_size(page: u32) -> vec2<f32> {
    switch page {
        case 0u { return vec2<f32>(64.0, 64.0); }
        case 1u { return vec2<f32>(128.0, 128.0); }
        case 2u { return vec2<f32>(256.0, 128.0); }
        case 3u { return vec2<f32>(256.0, 256.0); }
        case 4u { return vec2<f32>(256.0, 512.0); }
        case 5u { return vec2<f32>(512.0, 512.0); }
        case 6u { return vec2<f32>(1024.0, 256.0); }
        default { return vec2<f32>(1024.0, 1024.0); }
    }
}

fn sampled(s: sampler, page: u32, at: vec2<f32>, layer: u32) -> vec4<f32> {
    switch page {
        case 0u { return textureSampleLevel(tex0, s, at, layer, 0.0); }
        case 1u { return textureSampleLevel(tex1, s, at, layer, 0.0); }
        case 2u { return textureSampleLevel(tex2, s, at, layer, 0.0); }
        case 3u { return textureSampleLevel(tex3, s, at, layer, 0.0); }
        case 4u { return textureSampleLevel(tex4, s, at, layer, 0.0); }
        case 5u { return textureSampleLevel(tex5, s, at, layer, 0.0); }
        case 6u { return textureSampleLevel(tex6, s, at, layer, 0.0); }
        default { return textureSampleLevel(tex7, s, at, layer, 0.0); }
    }
}

fn loaded(page: u32, at: vec2<i32>, layer: u32) -> vec4<f32> {
    switch page {
        case 0u { return textureLoad(tex0, at, layer, 0); }
        case 1u { return textureLoad(tex1, at, layer, 0); }
        case 2u { return textureLoad(tex2, at, layer, 0); }
        case 3u { return textureLoad(tex3, at, layer, 0); }
        case 4u { return textureLoad(tex4, at, layer, 0); }
        case 5u { return textureLoad(tex5, at, layer, 0); }
        case 6u { return textureLoad(tex6, at, layer, 0); }
        default { return textureLoad(tex7, at, layer, 0); }
    }
}

// uv: in texels.
fn sample(l: Look, uv: vec2<f32>) -> vec4<f32> {
    let held = clamp(uv, l.low + 0.5, l.high + 0.5);
    let at = select(uv, held, vec2<bool>((l.clamped & 1u) != 0u, (l.clamped & 2u) != 0u)) / page_size(l.page);
    if (has(l, F_BILINEAR)) {
        return sampled(soft_sampler, l.page, at, l.layer);
    }
    return sampled(hard_sampler, l.page, at, l.layer);
}

// ---- Letters and menu pictures with round edges (as gs.wgsl sample_smooth, which has the reasons)
var<private> smooth_box: vec4<i32> = vec4<i32>(0, 0, -1, -1);
var<private> smooth_shift: vec2<f32> = vec2<f32>(0.0, 0.0);
var<private> smooth_rows: bool = false;
var<private> smooth_cover: f32 = 128.0;
// A sprite that is drawn no larger than its texels, without a filter: each of the console's dots shows one of them, and the
// samples of a dot all the same one (gs.wgsl shade_at).
var<private> whole_dots: vec2<bool> = vec2<bool>(false, false);
const SPRITE: u32 = 0x80000000u;  // (in the last word of its first vertex)

fn texel_of(l: Look, v: u32) -> vec2<f32> {
    let t = vec3<f32>(fat(v + 4u), fat(v + 5u), fat(v + 6u));
    if (has(l, F_FST)) {
        return t.xy / 16.0;
    }
    return t.xy / select(t.z, 1.0, t.z == 0.0) * l.size;
}

fn smooth_begin(l: Look, v0: u32) {
    let a = texel_of(l, v0);
    let b = texel_of(l, v0 + VERTEX_WORDS);
    let c = texel_of(l, v0 + 2u * VERTEX_WORDS);
    let low = min(a, min(b, c));
    let high = max(a, max(b, c));
    let p = vec2<f32>(fat(v0), fat(v0 + 1u));
    let q = vec2<f32>(fat(v0 + VERTEX_WORDS), fat(v0 + VERTEX_WORDS + 1u));
    let r = vec2<f32>(fat(v0 + 2u * VERTEX_WORDS), fat(v0 + 2u * VERTEX_WORDS + 1u));
    let size = max(p, max(q, r)) - min(p, min(q, r));
    let sprite = (data[v0 + 7u] & SPRITE) != 0u;
    if (!has(l, F_SMOOTH) || any(high - low > size * (0.95 * f32(SCALE)))) {
        if (sprite && (!has(l, F_BILINEAR) || (l.modes & 0x80000000u) != 0u)) {
            whole_dots = high - low >= size * 0.999;
        }
        return;
    }
    smooth_rows = high.y - low.y > size.y * 1.5;
    let part = fract(low);
    let half_in = abs(part - 0.5) < vec2<f32>(0.04) & abs(fract(high) - part) < vec2<f32>(0.04);
    smooth_shift = select(vec2<f32>(0.0), vec2<f32>(0.5), half_in);
    let first = vec2<i32>(floor(low - smooth_shift + 0.05));
    smooth_box = vec4<i32>(first, max(vec2<i32>(ceil(high - smooth_shift - 0.05)) - 1, first));
}

fn wrapped(l: Look, at: vec2<i32>) -> vec2<i32> {
    let held = clamp(at, vec2<i32>(l.low), vec2<i32>(l.high));
    let round = at & (vec2<i32>(l.part) - 1);
    return select(round, held, vec2<bool>((l.clamped & 1u) != 0u, (l.clamped & 2u) != 0u));
}

fn sample_smooth(l: Look, uv: vec2<f32>) -> vec4<f32> {
    let at = uv - smooth_shift - 0.5;
    let base = vec2<i32>(floor(at));
    let f = at - vec2<f32>(base);
    let g = 1.0 - f;
    let p = 1.0 + f;
    let q = 1.0 + g;
    let wa = ((-0.2666667 * p + 1.45) * p - 2.6) * p + 1.5333333;
    let wb = (0.8 * f - 1.45) * f * f + 0.7666667;
    let wc = (0.8 * g - 1.45) * g * g + 0.7666667;
    let wd = ((-0.2666667 * q + 1.45) * q - 2.6) * q + 1.5333333;
    let wx = vec4<f32>(wa.x, wb.x, wc.x, wd.x);
    var wy = vec4<f32>(wa.y, wb.y, wc.y, wd.y);
    if (smooth_rows) {
        wy = vec4<f32>(g.y * g.y * g.y, (3.0 * f.y - 6.0) * f.y * f.y + 4.0, (3.0 * g.y - 6.0) * g.y * g.y + 4.0, f.y * f.y * f.y) / 6.0;
    }
    var seen = vec3<f32>(0.0);
    var plain = vec3<f32>(0.0);
    var cover = 0.0;
    var least = 255.0;
    for (var j = 0; j < 4; j = j + 1) {
        for (var i = 0; i < 4; i = i + 1) {
            let place = clamp(base + vec2<i32>(i - 1, j - 1), smooth_box.xy, smooth_box.zw);
            let c = loaded(l.page, wrapped(l, place), l.layer) * 255.0;
            let w = wx[i] * wy[j];
            least = min(least, c.a);
            plain = plain + c.rgb * w;
            seen = seen + c.rgb * w * c.a;
            cover = cover + c.a * w;
        }
    }
    smooth_cover = select(128.0, cover, least < 0.5);
    var rgb = plain;
    if (cover > 0.5) {
        rgb = seen / cover;
    }
    return clamp(vec4<f32>(rgb, cover), vec4<f32>(0.0), vec4<f32>(255.0)) / 255.0;
}

// ---- After the upscaler: the depth of fewer samples for all of them (native.inl nat_put_back)
@group(1) @binding(0) var small_depth: texture_depth_2d;
@group(1) @binding(1) var<uniform> ratio: vec4<f32>;

@vertex
fn vs_stretch(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {
    return vec4<f32>(select(-1.0, 3.0, i == 1u), select(-1.0, 3.0, i == 2u), 0.5, 1.0);
}

@fragment
fn fs_stretch(@builtin(position) at: vec4<f32>) -> @builtin(frag_depth) f32 {
    return textureLoad(small_depth, vec2<i32>(floor(at.xy) * ratio.x), 0);
}

// ---- FRAME RATE: where a moment on the way shows a strip that is beyond the picture the game drew, and nothing was drawn there, what
// the picture before had (gs.wgsl mend() has the reasons, gpu.cpp tween_mend() the numbers).
@group(1) @binding(2) var other: texture_2d<f32>;
@group(1) @binding(3) var<uniform> mending: Params;

fn mnd(i: u32) -> u32 {
    return mending.v[i / 4u][i % 4u];
}

@fragment
fn fs_mend(@builtin(position) where_: vec4<f32>) -> @location(0) vec4<f32> {
    let size = vec2<i32>(i32(mnd(7u) & 0xFFFFu), i32(mnd(7u) >> 16u));
    let origin = vec2<i32>(i32(mnd(6u) & 0xFFFFu), i32(mnd(6u) >> 16u));
    let to = vec2<i32>(where_.xy);
    let at = to - origin;
    let inner = clamp(at, vec2<i32>(i32(mnd(8u) & 0xFFFFu), i32(mnd(9u) & 0xFFFFu)), size - 1 - vec2<i32>(i32(mnd(8u) >> 16u), i32(mnd(9u) >> 16u)));
    if (all(inner == at) || textureLoad(small_depth, to, 0) > 0.0) {
        discard;
    }
    let a = bitcast<f32>(mnd(14u));
    let z = max(textureLoad(small_depth, inner + origin, 0) * 16777216.0, a + 0.5);
    let w = bitcast<f32>(mnd(15u)) / (z - a);
    let samples = bitcast<f32>(mnd(11u));
    let offset = vec2<f32>(bitcast<f32>(mnd(12u)), bitcast<f32>(mnd(13u)));
    let p = vec4<f32>((vec2<f32>(to) / samples + offset) * w, z * w, w);
    let q = bitcast<vec4<f32>>(mending.v[4]) * p.x + bitcast<vec4<f32>>(mending.v[5]) * p.y + bitcast<vec4<f32>>(mending.v[6]) * p.z + bitcast<vec4<f32>>(mending.v[7]) * p.w;
    if (q.w <= 0.0) {
        discard;
    }
    let low = vec2<f32>(origin) / samples;
    let then = clamp(q.xy / q.w - offset, low, low + vec2<f32>(size) / samples - 1.0 / f32(SCALE)) * f32(SCALE);
    return textureLoad(other, vec2<i32>(then), 0);
}

struct Pixel {
    @location(0) @blend_src(0) color: vec4<f32>,
    @location(0) @blend_src(1) over: vec4<f32>,
}

@fragment
fn fs_tri(in: Corner) -> Pixel {
    let l = look_of(in.setup);
    let q = select(in.tex.z, 1.0, in.tex.z == 0.0);
    let scaled = select(in.tex.xy / q * l.size, in.tex.xy / 16.0, has(l, F_FST));
    let along = dpdx(scaled);
    let down = dpdy(scaled);
    // (A whisker more: the interpolation must not take a value that is whole at every corner to the one below.)
    var c = floor(in.color + 0.002);
    if (has(l, F_TME)) {
        var t: vec4<f32>;
        if (SMOOTH != 0u && in.first != 0u) {
            smooth_begin(l, in.first);
        }
        if (SMOOTH != 0u && smooth_box.z >= smooth_box.x) {
            t = sample_smooth(l, scaled);
        } else {
            var at = scaled;
            if (SMOOTH != 0u) {
                let within = vec2<f32>(vec2<u32>(in.at.xy) % SCALE);
                at = select(at, at - vec2<f32>(along.x, down.y) * within, whole_dots);
            }
            if (!has(l, F_BILINEAR)) {
                at = at + 0.004;  // (what falls on the line between two texels is the second's, whatever the interpolation made of it)
            }
            t = sample(l, at);
            let places = f32(prm(11u));
            if (SMOOTH == 0u && places > 1.0 && !has(l, F_FST) && has(l, F_BILINEAR)) {
                // GROUND DETAIL: places all over what the pixel covers, along its longer side first, are taken together.
                var long_way = along;
                var short_way = down;
                if (dot(long_way, long_way) < dot(short_way, short_way)) {
                    long_way = down;
                    short_way = along;
                }
                let covers = length(long_way);
                let n = clamp(ceil(covers), 1.0, places);
                if (n > 1.0 && covers < 4096.0) {
                    let across = select(vec2<f32>(0.0), short_way, dot(short_way, short_way) > 1.0);
                    var sum = vec4<f32>(0.0);
                    for (var i = 0.0; i < n; i = i + 1.0) {
                        sum = sum + sample(l, scaled + long_way * ((i + 0.5) / n - 0.5) + across * (fract(i * 0.618034 + 0.5) - 0.5));
                    }
                    t = vec4<f32>(sum.rgb / n, select(sum.a / n, t.a, has(l, F_ATE)));  // (what has holes keeps their edges)
                }
            }
        }
        t = floor(t * 255.0 + 0.5);
        let tcc = has(l, F_TCC);
        switch mode(l, 20u, 2u) {
            case 0u {
                let lit = min(floor(t * c / 128.0), vec4<f32>(255.0));
                c = vec4<f32>(lit.rgb, select(c.a, lit.a, tcc));
            }
            case 1u {
                c = vec4<f32>(t.rgb, select(c.a, t.a, tcc));
            }
            default {
                let rgb = min(floor(t.rgb * c.rgb / 128.0) + c.a, vec3<f32>(255.0));
                c = vec4<f32>(rgb, select(c.a, select(t.a, min(t.a + c.a, 255.0), mode(l, 20u, 2u) == 2u), tcc));
            }
        }
    }
    if (has(l, F_FGE)) {
        let f = floor(in.tex.w + 0.002);
        c = vec4<f32>(floor((f * c.rgb + (255.0 - f) * l.fog) / 256.0), c.a);
    }
    var ok = true;
    if (has(l, F_ATE)) {
        let a = u32(c.a);
        switch mode(l, 0u, 3u) {
            case 0u { ok = false; }
            case 1u { ok = true; }
            case 2u { ok = a < l.aref; }
            case 3u { ok = a <= l.aref; }
            case 4u { ok = a == l.aref; }
            case 5u { ok = a >= l.aref; }
            case 6u { ok = a > l.aref; }
            default { ok = a != l.aref; }
        }
    }
    let stays = mode(l, 4u, 2u) == 1u;  // (what fails is drawn all the same, without depth)
    if (!ok && !stays) {
        discard;
    }
    let faint = !ok || (SMOOTH != 0u && smooth_cover < 100.0 && has(l, F_ABE));
    if (faint != (SOFT != 0u)) {
        discard;
    }
    let rgb = c.rgb / 255.0;
    var out = Pixel(vec4<f32>(rgb, c.a / 255.0), vec4<f32>(1.0));
    if (has(l, F_ABE)) {
        let how = mode(l, 12u, 8u);
        let part = select(c.a, f32(l.fix), (how & 0x30u) == 0x20u) / 128.0;
        switch how & 0xCFu {
            case 0x44u {  // over what is there
                out.color = vec4<f32>(rgb * min(part, 1.0), out.color.a);
                out.over = vec4<f32>(min(part, 1.0));
            }
            case 0x48u, 0x42u {  // added to it, or taken away from it (the pipeline says which)
                out.color = vec4<f32>(rgb * part, out.color.a);
                out.over = vec4<f32>(0.0);
            }
            default {
            }
        }
    }
    return out;
}
