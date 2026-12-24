struct Blit {
    width: u32,
    height: u32,
    current: u32,
    previous: u32,
    blend: u32,
    out_width: u32,
    out_height: u32,
    options: u32,
}

@group(0) @binding(0) var<storage, read> pixels: array<u32>;
@group(0) @binding(1) var<uniform> blit: Blit;
// Host overlay (settings page): 640x448 RGBA over the game picture, on when options bit 8 is set.
@group(0) @binding(2) var<storage, read> overlay: array<u32>;

struct VertexOut {
    @builtin(position) position: vec4<f32>,
    @location(0) uv: vec2<f32>,
}

@vertex
fn vs(@builtin(vertex_index) i: u32) -> VertexOut {
    let p = vec2<f32>(f32((i << 1u) & 2u), f32(i & 2u));
    var o: VertexOut;
    o.position = vec4<f32>(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = vec2<f32>(p.x, 1.0 - p.y);
    return o;
}

fn texel(base: u32, x: i32, y: i32) -> vec4<f32> {
    let cx = u32(clamp(x, 0, i32(blit.width) - 1));
    let cy = u32(clamp(y, 0, i32(blit.height) - 1));
    return unpack4x8unorm(pixels[base + cy * blit.width + cx]);
}

// Shrinking (a 5x picture into a 1080-line window): every output pixel is the average of all the
// picture's pixels it covers. Four neighbours alone skip most of them, and thin lines and distant
// people flicker in and out between the ones that are read.
fn sample_area(base: u32, uv: vec2<f32>, size: vec2<f32>, ratio: vec2<f32>) -> vec4<f32> {
    let centre = uv * size;
    let lo = centre - ratio * 0.5;
    let hi = centre + ratio * 0.5;
    let x0 = i32(floor(lo.x));
    let y0 = i32(floor(lo.y));
    var sum = vec4<f32>(0.0);
    var weight = 0.0;
    for (var j = 0; j < 8; j++) {
        let y = y0 + j;
        let wy = min(hi.y, f32(y + 1)) - max(lo.y, f32(y));
        if (wy <= 0.0) { break; }
        for (var i = 0; i < 8; i++) {
            let x = x0 + i;
            let wx = min(hi.x, f32(x + 1)) - max(lo.x, f32(x));
            if (wx <= 0.0) { break; }
            sum += texel(base, x, y) * (wx * wy);
            weight += wx * wy;
        }
    }
    return sum / max(weight, 0.0001);
}

fn sample(base: u32, uv: vec2<f32>) -> vec4<f32> {
    let size = vec2<f32>(f32(blit.width), f32(blit.height));
    let ratio = size / vec2<f32>(f32(blit.out_width), f32(blit.out_height));
    if (max(ratio.x, ratio.y) > 1.0) { return sample_area(base, uv, size, max(ratio, vec2<f32>(1.0))); }
    let scale = max(floor(vec2<f32>(f32(blit.out_width), f32(blit.out_height)) / size), vec2<f32>(1.0));
    let t = uv * size;
    let d = fract(t) - 0.5;
    let region = 0.5 - 0.5 / scale;
    let p = floor(t) + (d - clamp(d, -region, region)) * scale;
    let origin = floor(p);
    let f = p - origin;
    let x = i32(origin.x);
    let y = i32(origin.y);
    let top = mix(texel(base, x, y), texel(base, x + 1, y), f.x);
    let bottom = mix(texel(base, x, y + 1), texel(base, x + 1, y + 1), f.x);
    return mix(top, bottom, f.y);
}

fn scene(uv: vec2<f32>) -> vec3<f32> {
    var c = sample(blit.current, uv).rgb;
    if (blit.blend != 0u) { c = (c + sample(blit.previous, uv).rgb) * 0.5; }
    return c;
}

fn luma(c: vec3<f32>) -> f32 { return dot(c, vec3<f32>(0.299, 0.587, 0.114)); }

fn edge_aa(uv: vec2<f32>, center: vec3<f32>) -> vec3<f32> {
    // Fast approximate edge AA, evaluated in image space. Flat regions return
    // unchanged, while edge direction controls subpixel reconstruction.
    let texel_step = 1.0 / vec2<f32>(f32(blit.width), f32(blit.height));
    let nw = luma(scene(uv + texel_step * vec2<f32>(-1.0, -1.0)));
    let ne = luma(scene(uv + texel_step * vec2<f32>(1.0, -1.0)));
    let sw = luma(scene(uv + texel_step * vec2<f32>(-1.0, 1.0)));
    let se = luma(scene(uv + texel_step * vec2<f32>(1.0, 1.0)));
    let m = luma(center);
    let low = min(m, min(min(nw, ne), min(sw, se)));
    let high = max(m, max(max(nw, ne), max(sw, se)));
    if (high - low < max(0.0312, high * 0.125)) { return center; }
    var direction = vec2<f32>(-((nw + ne) - (sw + se)), (nw + sw) - (ne + se));
    let reduce = max((nw + ne + sw + se) * 0.03125, 0.0078125);
    direction = clamp(direction / (min(abs(direction.x), abs(direction.y)) + reduce), vec2<f32>(-8.0), vec2<f32>(8.0)) * texel_step;
    let a = 0.5 * (scene(uv - direction / 6.0) + scene(uv + direction / 6.0));
    let b = a * 0.5 + 0.25 * (scene(uv - direction * 0.5) + scene(uv + direction * 0.5));
    let lb = luma(b);
    return select(b, a, lb < low || lb > high);
}

// The overlay is 640x448 times bits 12-15 of the options.
fn overlay_texel(x: i32, y: i32, w: i32, h: i32) -> vec4<f32> {
    return unpack4x8unorm(overlay[u32(clamp(y, 0, h - 1) * w + clamp(x, 0, w - 1))]);
}
fn overlay_at(uv: vec2<f32>) -> vec4<f32> {
    let times = i32((blit.options >> 12u) & 15u);
    if (times <= 1) { return overlay_texel(i32(uv.x * 640.0), i32(uv.y * 448.0), 640, 448); }
    let w = 640 * times;
    let h = 448 * times;
    let p = uv * vec2<f32>(f32(w), f32(h)) - 0.5;
    let x = i32(floor(p.x));
    let y = i32(floor(p.y));
    let f = fract(p);
    return mix(mix(overlay_texel(x, y, w, h), overlay_texel(x + 1, y, w, h), f.x), mix(overlay_texel(x, y + 1, w, h), overlay_texel(x + 1, y + 1, w, h), f.x), f.y);
}

@fragment
fn fs(in: VertexOut) -> @location(0) vec4<f32> {
    var c = scene(in.uv);
    if ((blit.options & 1u) != 0u) { c = edge_aa(in.uv, c); }
    if ((blit.options & 0x100u) != 0u) {
        let o = overlay_at(in.uv);
        c = mix(c, o.rgb, o.a);
    }
    return vec4<f32>(clamp(c, vec3<f32>(0.0), vec3<f32>(1.0)), 1.0);
}

// ---- FSR 1 (AMD FidelityFX Super Resolution 1.0, MIT licence), options bit 1 ---------------------
// For a picture smaller than the window in both directions. Two passes: fs_easu draws the picture
// at the window's size into a texture (edge-adaptive upsampling: a 12-tap kernel turned and
// stretched along the local edge), fs_rcas sharpens that into the window (contrast-adaptive, so
// flat areas and strong edges are left alone). Written after AMD's ffx_fsr1.h.
@group(0) @binding(3) var easu_out: texture_2d<f32>;

fn scene_texel(x: i32, y: i32) -> vec3<f32> {
    var c = texel(blit.current, x, y).rgb;
    if (blit.blend != 0u) { c = (c + texel(blit.previous, x, y).rgb) * 0.5; }
    return c;
}

fn fsr_luma(c: vec3<f32>) -> f32 { return c.b * 0.5 + (c.r * 0.5 + c.g); }

struct EasuDir {
    dir: vec2<f32>,
    len: f32,
}

// One of the four pixels around the sample point: its share (w) of the edge direction and of how
// edge-like the place is, from the cross of lumas  a / b c d / e  centred on it.
fn easu_set(acc: EasuDir, w: f32, la: f32, lb: f32, lc: f32, ld: f32, le: f32) -> EasuDir {
    var o = acc;
    let dir_x = ld - lb;
    var len_x = clamp(abs(dir_x) / max(max(abs(ld - lc), abs(lc - lb)), 0.00001), 0.0, 1.0);
    len_x *= len_x;
    let dir_y = le - la;
    var len_y = clamp(abs(dir_y) / max(max(abs(le - lc), abs(lc - la)), 0.00001), 0.0, 1.0);
    len_y *= len_y;
    o.dir += vec2<f32>(dir_x, dir_y) * w;
    o.len += (len_x + len_y) * w;
    return o;
}

struct EasuSum {
    c: vec3<f32>,
    w: f32,
}

fn easu_tap(acc: EasuSum, off: vec2<f32>, dir: vec2<f32>, len: vec2<f32>, lob: f32, clp: f32, c: vec3<f32>) -> EasuSum {
    let v = vec2<f32>(off.x * dir.x + off.y * dir.y, off.y * dir.x - off.x * dir.y) * len;
    let d2 = min(dot(v, v), clp);
    var wb = 0.4 * d2 - 1.0;
    var wa = lob * d2 - 1.0;
    wb *= wb;
    wa *= wa;
    wb = 1.5625 * wb - 0.5625;
    let w = wb * wa;
    return EasuSum(acc.c + c * w, acc.w + w);
}

fn easu(ip: vec2<f32>) -> vec3<f32> {
    let in_size = vec2<f32>(f32(blit.width), f32(blit.height));
    let out_size = vec2<f32>(f32(blit.out_width), f32(blit.out_height));
    var pp = (ip + 0.5) * in_size / out_size - 0.5;
    let fp = floor(pp);
    pp -= fp;
    let x = i32(fp.x);
    let y = i32(fp.y);
    //   b c
    // e f g h
    // i j k l
    //   n o
    let b = scene_texel(x, y - 1);
    let c = scene_texel(x + 1, y - 1);
    let e = scene_texel(x - 1, y);
    let f = scene_texel(x, y);
    let g = scene_texel(x + 1, y);
    let h = scene_texel(x + 2, y);
    let i = scene_texel(x - 1, y + 1);
    let j = scene_texel(x, y + 1);
    let k = scene_texel(x + 1, y + 1);
    let l = scene_texel(x + 2, y + 1);
    let n = scene_texel(x, y + 2);
    let o = scene_texel(x + 1, y + 2);
    let bl = fsr_luma(b);
    let cl = fsr_luma(c);
    let el = fsr_luma(e);
    let fl = fsr_luma(f);
    let gl = fsr_luma(g);
    let hl = fsr_luma(h);
    let il = fsr_luma(i);
    let jl = fsr_luma(j);
    let kl = fsr_luma(k);
    let ll = fsr_luma(l);
    let nl = fsr_luma(n);
    let ol = fsr_luma(o);
    var d = EasuDir(vec2<f32>(0.0), 0.0);
    d = easu_set(d, (1.0 - pp.x) * (1.0 - pp.y), bl, el, fl, gl, jl);
    d = easu_set(d, pp.x * (1.0 - pp.y), cl, fl, gl, hl, kl);
    d = easu_set(d, (1.0 - pp.x) * pp.y, fl, il, jl, kl, nl);
    d = easu_set(d, pp.x * pp.y, gl, jl, kl, ll, ol);
    var dir = d.dir;
    let dir_r = dot(dir, dir);
    if (dir_r < 1.0 / 32768.0) {
        dir = vec2<f32>(1.0, dir.y);
    } else {
        dir *= inverseSqrt(dir_r);
    }
    var len = d.len * 0.5;
    len *= len;
    let stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));
    let len2 = vec2<f32>(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    let lob = 0.5 + ((0.25 - 0.04) - 0.5) * len;
    let clp = 1.0 / lob;
    let lowest = min(min(f, g), min(j, k));
    let highest = max(max(f, g), max(j, k));
    var sum = EasuSum(vec3<f32>(0.0), 0.0);
    sum = easu_tap(sum, vec2<f32>(0.0, -1.0) - pp, dir, len2, lob, clp, b);
    sum = easu_tap(sum, vec2<f32>(1.0, -1.0) - pp, dir, len2, lob, clp, c);
    sum = easu_tap(sum, vec2<f32>(-1.0, 1.0) - pp, dir, len2, lob, clp, i);
    sum = easu_tap(sum, vec2<f32>(0.0, 1.0) - pp, dir, len2, lob, clp, j);
    sum = easu_tap(sum, vec2<f32>(0.0, 0.0) - pp, dir, len2, lob, clp, f);
    sum = easu_tap(sum, vec2<f32>(-1.0, 0.0) - pp, dir, len2, lob, clp, e);
    sum = easu_tap(sum, vec2<f32>(1.0, 1.0) - pp, dir, len2, lob, clp, k);
    sum = easu_tap(sum, vec2<f32>(2.0, 1.0) - pp, dir, len2, lob, clp, l);
    sum = easu_tap(sum, vec2<f32>(2.0, 0.0) - pp, dir, len2, lob, clp, h);
    sum = easu_tap(sum, vec2<f32>(1.0, 0.0) - pp, dir, len2, lob, clp, g);
    sum = easu_tap(sum, vec2<f32>(1.0, 2.0) - pp, dir, len2, lob, clp, o);
    sum = easu_tap(sum, vec2<f32>(0.0, 2.0) - pp, dir, len2, lob, clp, n);
    return min(highest, max(lowest, sum.c / sum.w));
}

@fragment
fn fs_easu(in: VertexOut) -> @location(0) vec4<f32> {
    return vec4<f32>(easu(floor(in.position.xy)), 1.0);
}

fn rcas_texel(p: vec2<i32>, dims: vec2<i32>) -> vec3<f32> {
    return textureLoad(easu_out, clamp(p, vec2<i32>(0), dims - vec2<i32>(1)), 0).rgb;
}

@fragment
fn fs_rcas(in: VertexOut) -> @location(0) vec4<f32> {
    let dims = vec2<i32>(textureDimensions(easu_out));
    let p = vec2<i32>(in.uv * vec2<f32>(dims));
    //   b
    // d e f
    //   h
    let b = rcas_texel(p + vec2<i32>(0, -1), dims);
    let d = rcas_texel(p + vec2<i32>(-1, 0), dims);
    let e = rcas_texel(p, dims);
    let f = rcas_texel(p + vec2<i32>(1, 0), dims);
    let h = rcas_texel(p + vec2<i32>(0, 1), dims);
    let lowest = min(min(b, d), min(f, h));
    let highest = max(max(b, d), max(f, h));
    // The strongest negative lobe that cannot push the result outside 0..1.
    let hit_low = min(lowest, e) / max(4.0 * highest, vec3<f32>(0.00001));
    let hit_high = (vec3<f32>(1.0) - max(highest, e)) / min(4.0 * lowest - vec3<f32>(4.0), vec3<f32>(-0.00001));
    let lobe3 = max(-hit_low, hit_high);
    let sharpness = exp2(-f32((blit.options >> 16u) & 0xFFu) * 0.1);  // options bits 16-23: tenths of a stop less sharp
    let lobe = max(-0.1875, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * sharpness;
    var c = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
    if ((blit.options & 0x100u) != 0u) {
        let o = overlay_at(in.uv);
        c = mix(c, o.rgb, o.a);
    }
    return vec4<f32>(clamp(c, vec3<f32>(0.0), vec3<f32>(1.0)), 1.0);
}
