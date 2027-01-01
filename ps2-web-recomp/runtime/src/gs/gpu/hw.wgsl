enable dual_source_blending;
// Triangle strips drawn by the graphics card's own triangle hardware (gpu.cpp "Hardware batches"),
// instead of the tile lists of gs.wgsl's raster. The frame and z buffer under a batch are copied out
// of the emulated memory into two textures (fs_load), the triangles drawn over them in order (vs_tri,
// fs_tri), and the textures copied back (gs.wgsl hw_store). Coverage is the same by construction: the
// emulated GS and the hardware both take a sample that lies on an edge for a top or left edge only,
// and the vertices' 1/16 pixel positions stay exact at every scale.
//
// What gpu.cpp lets through: frame CT32, z of 24 bits or fewer, no destination alpha test, blending
// off or (Cs - Cd) * As / 128 + Cd, and an alpha test that drops the pixel or its z when it fails.
// gpu.cpp puts the parts of gs.wgsl between its [hw ... hw] marks where the shared line below is.

struct Params {
    v: array<vec4<u32>, 16>,
}

@group(0) @binding(0) var<storage, read> vram: array<u32>;
@group(0) @binding(1) var<storage, read> tables: array<u32>;
@group(0) @binding(2) var<uniform> params: Params;
@group(0) @binding(3) var<storage, read> data: array<u32>;
@group(0) @binding(4) var<storage, read> clut: array<u32>;
@group(0) @binding(5) var<storage, read> decoded: array<u32>;
@group(0) @binding(6) var<storage, read> skinned: array<u32>;

// 1: the pixels whose alpha test fails (drawn without writing z); 0: the others.
override SOFT: u32 = 0u;

//@shared@

fn load_texel(l: Loc, k: u32) -> u32 {
    return load_at(l, k);
}

const SETUP_WORDS: u32 = 25u;
const VERTEX_WORDS: u32 = 8u;

// Parameters: 0 vertices, 1 triangles, 2 setups (word offsets in data), 3 target width, 4 target height
// (samples), 5 what a z of 1.0 stands for (2^16 or 2^24).
fn fat(i: u32) -> f32 {
    return bitcast<f32>(data[i]);
}

fn sample_index(x: u32, y: u32) -> u32 {
    return (y % SCALE) * SCALE + x % SCALE;
}

struct Loaded {
    @location(0) color: vec4<f32>,
    @builtin(frag_depth) depth: f32,
}

@vertex
fn vs_load(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {
    return vec4<f32>(select(-1.0, 3.0, i == 1u), select(-1.0, 3.0, i == 2u), 0.5, 1.0);
}

@fragment
fn fs_load(@builtin(position) at: vec4<f32>) -> Loaded {
    let s = setup_fields(prm(2u));
    let x = u32(at.x);
    let y = u32(at.y);
    let k = sample_index(x, y);
    let c = load_at(addr(fmt_of(s.fpsm, s.fbp, s.fbw), x / SCALE, y / SCALE), k);
    let z = load_at(addr(fmt_of(s.zpsm, s.zbp, s.fbw), x / SCALE, y / SCALE), k);
    return Loaded(unpack4x8unorm(c), f32(z) / f32(prm(5u)));
}

struct Corner {
    @builtin(position) at: vec4<f32>,
    @location(0) @interpolate(linear) color: vec4<f32>,
    @location(1) @interpolate(linear) tex: vec4<f32>,
    @location(2) @interpolate(linear) z: f32,
    @location(3) @interpolate(flat) setup: u32,
}

// Vertex numbers from here on are of vertices the graphics card worked out itself (skin.wgsl): three
// corners for each of them, the triangle that ends on it, if one does.
const SKIN_BASE: u32 = 805306368u;
const NEARER: f32 = 4.0;  // steps of z: more than the hardware's own rounding

// highest: the highest z of the triangle's three. A z that does not fit the buffer is cut off at the pixel, not at the
// corner, so such a triangle counts as nearer than everything.
fn corner(x: f32, y: f32, z: u32, highest: u32, c: u32, tex: vec3<f32>, tail: u32) -> Corner {
    var px = x * f32(SCALE) + 0.5;
    var py = y * f32(SCALE) + 0.5;
    if (prm(12u) != 0u) {  // under the upscaler: gs.wgsl raster has the same
        px = (x - bitcast<f32>(prm(13u))) * bitcast<f32>(prm(12u)) + 0.5;
        py = (y - bitcast<f32>(prm(14u))) * bitcast<f32>(prm(12u)) + 0.5;
    }
    let nearest = select((f32(z) + NEARER) / f32(prm(5u)), 1.0, highest + 8u > prm(5u));  // (for @early_depth_test)
    var out: Corner;
    out.at = vec4<f32>(px / f32(prm(3u)) * 2.0 - 1.0, 1.0 - py / f32(prm(4u)) * 2.0, nearest, 1.0);
    out.color = vec4<f32>(f32(c & 0xFFu), f32((c >> 8u) & 0xFFu), f32((c >> 16u) & 0xFFu), f32(c >> 24u));
    out.tex = vec4<f32>(tex, f32(tail & 0xFFu));
    out.z = f32(z);
    out.setup = prm(2u) + ((tail >> 8u) & 0x7FFFFFu) * SETUP_WORDS;
    return out;
}

// Three corners a triangle, taken from the strip's vertices; a triangle is its first vertex. Without
// F_IIP the last vertex's colour is the whole triangle's.
@vertex
fn vs_tri(@builtin(vertex_index) i: u32) -> Corner {
    if (i >= SKIN_BASE) {
        let last = (i - SKIN_BASE) / 3u * VERTEX_WORDS;
        let tail = skinned[last + 7u];
        if ((tail >> 31u) == 0u) {
            var none: Corner;
            none.at = vec4<f32>(0.0, 0.0, 0.5, 1.0);
            return none;
        }
        let v = last - (2u - i % 3u) * VERTEX_WORDS;
        let row = prm(2u) + ((tail >> 8u) & 0x7FFFFFu) * SETUP_WORDS;
        let c = skinned[select(last, v, (data[row] & F_IIP) != 0u) + 3u];
        let highest = max(skinned[last + 2u], max(skinned[last + 2u - VERTEX_WORDS], skinned[last + 2u - 2u * VERTEX_WORDS]));
        return corner(bitcast<f32>(skinned[v]), bitcast<f32>(skinned[v + 1u]), skinned[v + 2u], highest, c,
                      vec3<f32>(bitcast<f32>(skinned[v + 4u]), bitcast<f32>(skinned[v + 5u]), bitcast<f32>(skinned[v + 6u])), skinned[v + 7u]);
    }
    let first = data[prm(1u) + i / 3u];
    let v = prm(0u) + (first + i % 3u) * VERTEX_WORDS;
    let last = prm(0u) + (first + 2u) * VERTEX_WORDS;
    let row = prm(2u) + (data[v + 7u] >> 8u) * SETUP_WORDS;
    let c = data[select(last, v, (data[row] & F_IIP) != 0u) + 3u];
    let highest = max(data[last + 2u], max(data[last + 2u - VERTEX_WORDS], data[last + 2u - 2u * VERTEX_WORDS]));
    return corner(fat(v), fat(v + 1u), data[v + 2u], highest, c, vec3<f32>(fat(v + 4u), fat(v + 5u), fat(v + 6u)), data[v + 7u]);
}

struct Pixel {
    @location(0) @blend_src(0) color: vec4<f32>,
    @location(0) @blend_src(1) over: vec4<f32>,
    @builtin(frag_depth) depth: f32,
}

// gs.wgsl plot() for what gpu.cpp lets through, up to the blending.
// gpu.cpp puts @early_depth_test(less_equal) in the next line where the card can: the z written is never above the one
// corner() gave the triangle, so a pixel that is behind what is there already is dropped before any of this is worked out.
//@early@
@fragment
fn fs_tri(in: Corner) -> Pixel {
    let depth_q = select(in.tex.z, 1.0, in.tex.z == 0.0);
    let along = dpdx(in.tex.xy / depth_q);
    let down = dpdy(in.tex.xy / depth_q);
    if (SOFT != 0u) {  // a stretch of soft edges may have others between (gpu.cpp hw_spans)
        let modes = data[in.setup + 7u];
        if ((data[in.setup] & F_ATE) == 0u || (modes & 7u) == 1u || ((modes >> 4u) & 3u) != 1u) {
            discard;
        }
    }
    var s = setup_fields(in.setup);
    let sx = u32(in.at.x);
    let sy = u32(in.at.y);
    let k = sample_index(sx, sy);
    // A whisker is added before what the interpolation gives is cut off to an integer: the hardware's
    // own rounding must not take a value that is a whole number at every corner to the one below.
    let z = min(u32(max(in.z + 0.002, 0.0)), s.zmax);
    let c = vec4<i32>(in.color + 0.002);
    var r = c.x;
    var g = c.y;
    var b = c.z;
    var a = c.w;
    if (has(s, F_TME)) {
        var u: f32;
        var v: f32;
        if (has(s, F_FST)) {
            u = in.tex.x / 16.0;
            v = in.tex.y / 16.0;
        } else {
            var q = in.tex.z;
            if (q == 0.0) {
                q = 1.0;
            }
            u = in.tex.x / q * f32(1u << s.tw);
            v = in.tex.y / q * f32(1u << s.th);
        }
        if (LEAN == 0u && s.dec == 0xFFFFFFFFu) {
            s.tf = fmt_of(s.tpsm, s.tbp, s.tbw);
        }
        var t = sample(s, u, v, k);
        let places = f32(prm(11u));
        if (LEAN == 0u && places > 1.0 && !has(s, F_FST) && has(s, F_BILINEAR)) {
            // GROUND DETAIL: a pixel far off covers many texels, and the console takes one place of them. Here places all over
            // what the pixel covers, along its longer side first, are taken together.
            let size = vec2<f32>(f32(1u << s.tw), f32(1u << s.th));
            var long_way = along * size;
            var short_way = down * size;
            if (dot(long_way, long_way) < dot(short_way, short_way)) {
                let other = long_way;
                long_way = short_way;
                short_way = other;
            }
            let covers = length(long_way);
            let n = clamp(ceil(covers), 1.0, places);
            if (n > 1.0 && covers < 4096.0) {
                let across = select(vec2<f32>(0.0), short_way, dot(short_way, short_way) > 1.0);
                var sum = vec4<f32>(0.0);
                for (var i = 0.0; i < n; i = i + 1.0) {
                    let at = vec2<f32>(u, v) + long_way * ((i + 0.5) / n - 0.5) + across * (fract(i * 0.618034 + 0.5) - 0.5);
                    let c4 = sample(s, at.x, at.y, k);
                    sum = sum + vec4<f32>(f32(c4 & 0xFFu), f32((c4 >> 8u) & 0xFFu), f32((c4 >> 16u) & 0xFFu), f32(c4 >> 24u));
                }
                let mean = vec4<u32>(sum / n + 0.5);
                let alpha = select(mean.w, t >> 24u, has(s, F_ATE));  // (what has holes keeps their edges)
                t = mean.x | (mean.y << 8u) | (mean.z << 16u) | (alpha << 24u);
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
            default {
                r = clamp255(((tr * r) >> 7u) + a);
                g = clamp255(((tg * g) >> 7u) + a);
                b = clamp255(((tb * b) >> 7u) + a);
                if (tcc) {
                    a = select(ta, clamp255(ta + a), mode(s, 20u, 2u) == 2u);
                }
            }
        }
    }
    if (has(s, F_FGE)) {
        let f = i32(in.tex.w + 0.002);
        r = (f * r + (255 - f) * i32(s.fogcol & 0xFFu)) >> 8u;
        g = (f * g + (255 - f) * i32((s.fogcol >> 8u) & 0xFFu)) >> 8u;
        b = (f * b + (255 - f) * i32((s.fogcol >> 16u) & 0xFFu)) >> 8u;
    }
    var ok = true;
    if (has(s, F_ATE)) {
        let av = u32(a);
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
    }
    if (ok != (SOFT == 0u)) {
        discard;
    }
    var over = 1.0;
    if (has(s, F_ABE)) {
        over = f32(a) / 128.0;
    }
    return Pixel(vec4<f32>(f32(r), f32(g), f32(b), f32(a)) / 255.0, vec4<f32>(over), f32(z) / f32(prm(5u)));
}
