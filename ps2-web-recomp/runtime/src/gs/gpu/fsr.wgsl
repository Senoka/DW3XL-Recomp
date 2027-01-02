// FSR 2: the battle's picture, drawn with few samples and each time a part of a sample aside, and what is left
// of the pictures before it, put together into one with all the samples (fsr.inl calls these in order).
//
// Written after AMD FidelityFX Super Resolution 2.2 (ffx_fsr2_*.h; Copyright (c) 2022-2023 Advanced Micro
// Devices, Inc., MIT licence, see LICENSES), with these differences: colours are 0 to 1 as they come, so there is
// no exposure; distances are the camera's w; new locks are bits in a buffer; and a sample lies at its pixel's
// corner here, as in the emulated GS, not at its middle; and where nothing moves the past is held on to for longer:
// the game's textures have no smaller versions, so its ground is all glitter.
//
// "Small": the picture as drawn, f(9).x samples a pixel of the game's. "Large": as it is wanted, f(35).z a pixel.

struct Fx {
    v: array<vec4<f32>, 44>,
}

@group(0) @binding(0) var<uniform> fx: Fx;            // as fx.wgsl's; 35: how far aside, large samples a pixel, start anew;
                                                       // 36: the view's size in pixels, how many ways aside there are, sharpness
@group(0) @binding(1) var smooth_s: sampler;
@group(0) @binding(2) var color_t: texture_2d<f32>;    // small: the picture; for rcas large
@group(0) @binding(3) var depth_t: texture_depth_2d;   // small
@group(0) @binding(4) var near_t: texture_2d<f32>;     // small: movement (pixels of the game's), distance, brightness
@group(0) @binding(5) var ready_t: texture_2d<f32>;    // small: YCoCg, how much of it was hidden before
@group(0) @binding(6) var mask_t: texture_2d<f32>;     // small: how little the past is worth, by what it is and by how it moves
@group(0) @binding(7) var before_t: texture_2d<f32>;   // large: the last result
@group(0) @binding(8) var lock_t: texture_2d<f32>;     // large: thin things kept: for how long, their brightness
@group(0) @binding(9) var lumas_t: texture_2d<f32>;    // large: the last four brightnesses
@group(0) @binding(10) var shade_t: texture_2d<f32>;   // a sixteenth of small: brightness around
@group(0) @binding(11) var object_t: texture_2d<f32>;  // small: where people's pixels were, for those that are known
@group(0) @binding(12) var<storage, read_write> bits: array<atomic<u32>>;  // written: by dilate the last picture's distances, by judge the new locks
@group(0) @binding(18) var<storage, read> kept: array<u32>;               // read: by judge those distances, by accumulate those locks. (Two bindings,
                                                       // for what is read as an atomic never comes out of the card's fast memory.)
@group(0) @binding(13) var out_a: texture_storage_2d<rgba16float, write>;
@group(0) @binding(14) var out_b: texture_storage_2d<rgba16float, write>;
@group(0) @binding(15) var out_c: texture_storage_2d<rgba8unorm, write>;
@group(0) @binding(16) var out_d: texture_storage_2d<rgba32float, write>;
@group(0) @binding(17) var out_e: texture_storage_2d<r32float, write>;     // for `hand` alone

fn f(i: u32) -> vec4<f32> {
    return fx.v[i];
}

fn small_size() -> vec2<i32> {
    return vec2<i32>(ceil(f(36u).xy * f(9u).x));
}

fn large_size() -> vec2<i32> {
    return vec2<i32>(f(36u).xy * f(35u).z);
}

// Small samples for one large one, one way.
fn ratio() -> f32 {
    return f(9u).x / f(35u).z;
}

fn luma(c: vec3<f32>) -> f32 {
    return dot(c, vec3<f32>(0.2126, 0.7152, 0.0722));
}

fn to_ycocg(c: vec3<f32>) -> vec3<f32> {
    return vec3<f32>(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

fn to_rgb(c: vec3<f32>) -> vec3<f32> {
    return vec3<f32>(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

fn held(p: vec2<i32>, size: vec2<i32>) -> vec2<i32> {
    return clamp(p, vec2<i32>(0), size - 1);
}

fn within(p: vec2<i32>, size: vec2<i32>) -> bool {
    return p.x >= 0 && p.y >= 0 && p.x < size.x && p.y < size.y;
}

fn far_at(p: vec2<i32>) -> f32 {
    let z = textureLoad(depth_t, p, 0) * f(10u).w + 0.5 - f(10u).x;
    return f(10u).y / max(z, 0.25);  // (nothing drawn there: as far as can be, not behind the camera)
}

// From a sample to where it was in the last picture, in the game's pixels, neither picture's shift counted.
fn moved(p: vec2<i32>, w: f32) -> vec2<f32> {
    let known = textureLoad(object_t, p, 0);
    if (known.w > 0.0 && f(37u).z > 0.0) {
        return known.xy;
    }
    let at = vec2<f32>(p) / f(9u).x + f(9u).yz;
    let world = vec4<f32>(w * (at.x * f(0u).xyz + at.y * f(1u).xyz + f(10u).x * f(2u).xyz + f(3u).xyz) + f(10u).y * f(2u).xyz, 1.0);
    let old = world.x * f(4u) + world.y * f(5u) + world.z * f(6u) + f(7u);
    if (old.w < 1.0) {
        return vec2<f32>(0.0);
    }
    let by = old.xy / old.w - at;
    return clamp(by, vec2<f32>(-2000.0), vec2<f32>(2000.0));
}

// The picture's colour. Where two of the game's surfaces do not quite meet, a lone row of samples in between shows
// what is behind them, or the ground's lower layer, now here and now there as the picture is shifted (the game's
// own samples mostly fall beside them). There the colour is that of the samples on both sides.
fn color_at(p: vec2<i32>, size: vec2<i32>) -> vec3<f32> {
    return color_and_way(p, size).rgb;
}

// a: 0 its own colour, 1 that of the samples above and below, 2 of those to the sides.
fn color_and_way(p: vec2<i32>, size: vec2<i32>) -> vec4<f32> {
    let own = textureLoad(color_t, p, 0).rgb;
    let w = far_at(p);
    for (var i = 0; i < 2; i = i + 1) {
        let way = select(vec2<i32>(0, 1), vec2<i32>(1, 0), i == 1);
        let a = held(p - way, size);
        let b = held(p + way, size);
        let wa = far_at(a);
        let wb = far_at(b);
        let far = max(wa, wb);
        let near = min(wa, wb);
        let ca = textureLoad(color_t, a, 0).rgb;
        let cb = textureLoad(color_t, b, 0).rgb;
        if (w > 4.0 * far && far < 2.5 * near) {
            return vec4<f32>((ca + cb) * 0.5, f32(i + 1));
        }
        if (w >= near * 0.98) {  // on the same plane, or the sky
            let la = luma(ca);
            let lb = luma(cb);
            let lo = luma(own);
            if (min(abs(lo - la), abs(lo - lb)) > 0.12 + 2.0 * abs(la - lb) && (lo - la) * (lo - lb) > 0.0) {
                return vec4<f32>((ca + cb) * 0.5, f32(i + 1));
            }
        }
    }
    return vec4<f32>(own, 0.0);
}

// --- the nearest thing around each sample, how it moved, and where that puts it in the last picture

@compute @workgroup_size(8, 8)
fn dilate(@builtin(global_invocation_id) id: vec3<u32>) {
    let size = small_size();
    let p = vec2<i32>(id.xy);
    if (!within(p, size)) {
        return;
    }
    var at = p;
    var w = far_at(p);
    for (var y = -1; y <= 1; y = y + 1) {
        for (var x = -1; x <= 1; x = x + 1) {
            let q = p + vec2<i32>(x, y);
            if ((x != 0 || y != 0) && within(q, size)) {
                let v = far_at(q);
                if (v < w) {
                    w = v;
                    at = q;
                }
            }
        }
    }
    let by = moved(at, w);
    let c = color_and_way(p, size);
    // (which samples the colour is of goes along as the two signs: judge() takes it from there)
    textureStore(out_d, p, vec4<f32>(by, select(w, -w, c.a == 2.0), pow(max(luma(c.rgb), 1e-4), 1.0 / 6.0) * select(1.0, -1.0, c.a > 0.0)));
    let to = vec2<f32>(p) + select(by, vec2<f32>(0.0), length(by) * f(35u).z < 0.1) * f(9u).x;
    let base = vec2<i32>(floor(to));
    let part = fract(to);
    for (var i = 0; i < 4; i = i + 1) {
        let o = vec2<i32>(i & 1, i >> 1u);
        let weight = select(1.0 - part.x, part.x, o.x == 1) * select(1.0 - part.y, part.y, o.y == 1);
        let q = base + o;
        if (weight > 0.01 && within(q, size)) {
            atomicMax(&bits[u32(q.y * size.x + q.x)], 0xFFFFFFFFu - bitcast<u32>(w));
        }
    }
}

// The distance the last picture had there, going by this one. Nothing came there: far off.
fn old_far(p: vec2<i32>, size: vec2<i32>) -> f32 {
    let v = kept[u32(p.y * size.x + p.x)];
    return select(bitcast<f32>(0xFFFFFFFFu - v), 1e30, v == 0u);
}

// --- brightness around, to notice that the light has changed

@compute @workgroup_size(8, 8)
fn around(@builtin(global_invocation_id) id: vec3<u32>) {
    let size = small_size();
    let p = vec2<i32>(id.xy);
    if (!within(p * 16, size)) {
        return;
    }
    let texel = 1.0 / vec2<f32>(textureDimensions(color_t));
    var sum = 0.0;
    for (var y = 0; y < 4; y = y + 1) {
        for (var x = 0; x < 4; x = x + 1) {
            let at = min(vec2<f32>(p * 16) + vec2<f32>(f32(x), f32(y)) * 4.0 + 2.0, vec2<f32>(size) - 1.0);
            sum = sum + log(max(luma(textureSampleLevel(color_t, smooth_s, at * texel, 0.0).rgb), 1e-4));
        }
    }
    textureStore(out_b, p, vec4<f32>(pow(exp(sum / 16.0), 1.0 / 6.0), 0.0, 0.0, 0.0));
}

// --- what was hidden in the last picture, what moves against its surroundings, and thin things to hold on to

fn hidden(to: vec2<f32>, w: f32, size: vec2<i32>) -> f32 {
    let base = vec2<i32>(floor(to));
    let part = fract(to);
    var sum = 0.0;
    var weights = 0.0;
    let power = mix(1.0, 3.0, clamp(length(vec2<f32>(size)) / 2202.9, 0.0, 1.0));
    // How far apart two things must be to count: AMD's constant, for a view as wide as this one.
    let wide = length(vec2<f32>(320.0, 112.0) / f(33u).xy * f(10u).z);
    let apart = 1.37e-05 * sqrt(1.0 + wide * wide) * length(vec2<f32>(size));
    for (var i = 0; i < 4; i = i + 1) {
        let o = vec2<i32>(i & 1, i >> 1u);
        let weight = select(1.0 - part.x, part.x, o.x == 1) * select(1.0 - part.y, part.y, o.y == 1);
        let q = base + o;
        if (weight > 0.01 && within(q, size)) {
            let old = old_far(q, size);
            let gap = w - old;
            if (gap > 0.0) {
                sum = sum + pow(clamp((apart * max(w, old) + 0.5) / gap, 0.0, 1.0), power) * weight;
                weights = weights + weight;
            }
        }
    }
    return select(0.0, clamp(1.0 - sum / max(weights, 1e-6), 0.0, 1.0), weights > 0.0);
}

var<private> around_it: array<vec4<f32>, 9>;  // dilate's for the sample and the eight around it, without their signs

fn thin() -> bool {
    let own = around_it[4].w;
    var like = 16u;
    var least = 1e30;
    var most = 0.0;
    for (var i = 0u; i < 9u; i = i + 1u) {
        if (i != 4u) {
            let v = around_it[i].w;
            if (max(v, own) < 1.05 * min(v, own)) {
                like = like | (1u << i);
            } else {
                least = min(least, v);
                most = max(most, v);
            }
        }
    }
    if (own <= most && own >= least) {
        return false;
    }
    return (like & 27u) != 27u && (like & 54u) != 54u && (like & 216u) != 216u && (like & 432u) != 432u;
}

@compute @workgroup_size(8, 8)
fn judge(@builtin(global_invocation_id) id: vec3<u32>) {
    let size = small_size();
    let p = vec2<i32>(id.xy);
    if (!within(p, size)) {
        return;
    }
    let signed = textureLoad(near_t, p, 0);
    let own = vec4<f32>(signed.xy, abs(signed.zw));
    for (var i = 0; i < 9; i = i + 1) {
        let v = textureLoad(near_t, held(p + vec2<i32>(i % 3 - 1, i / 3 - 1), size), 0);
        around_it[i] = vec4<f32>(v.xy, abs(v.zw));
    }
    let by = select(own.xy, vec2<f32>(0.0), length(own.xy) * f(35u).z < 0.01);
    var clip = hidden(vec2<f32>(p) + by * f(9u).x, own.z, size);
    let d0 = old_far(held(p + vec2<i32>(0, -1), size), size);
    let d1 = old_far(p, size);
    let d2 = old_far(held(p + vec2<i32>(0, 1), size), size);
    if (d0 - d1 > d1 * 0.01 && d1 - d2 > d2 * 0.01) {
        clip = 0.0;  // (a floor seen at a slant)
    }
    var c: vec3<f32>;
    if (signed.w < 0.0) {
        let way = select(vec2<i32>(0, 1), vec2<i32>(1, 0), signed.z < 0.0);
        c = (textureLoad(color_t, held(p - way, size), 0).rgb + textureLoad(color_t, held(p + way, size), 0).rgb) * 0.5;
    } else {
        c = textureLoad(color_t, p, 0).rgb;
    }
    c = max(c, vec3<f32>(0.0));
    textureStore(out_a, p, vec4<f32>(to_ycocg(c), clip));

    var least = 1.0;
    let mine = own.xy;
    var most = length(mine);
    if (most * f(9u).x > 0.01) {
        for (var i = 0; i < 9; i = i + 1) {
            let other = around_it[i].xy;
            most = max(most, length(other));
            least = min(least, dot(other / most, mine / most));
        }
    }
    let parting = clamp(1.0 - least, 0.0, 1.0) * clamp(most / (0.01 * f(36u).x), 0.0, 1.0);
    textureStore(out_b, p, vec4<f32>(select(0.0, textureLoad(object_t, p, 0).z, f(37u).z > 0.0), parting, 0.0, 0.0));

    if (thin()) {
        let large = large_size();
        let q = vec2<i32>(round((vec2<f32>(p) + f(35u).xy * f(9u).x) / ratio()));
        if (within(q, large)) {
            let bit = u32(q.y * large.x + q.x);
            atomicOr(&bits[bit / 32u], 1u << (bit % 32u));
        }
    }
}

// --- the new picture

fn lanczos2(x: f32) -> f32 {
    let a = min(abs(x), 2.0);
    if (a < 1e-3) {
        return 1.0;
    }
    let t = 3.14159265 * a;
    return sin(t) / t * sin(t * 0.5) / (t * 0.5);
}

// AMD's stand-in for it, from the distance squared.
fn lanczos2_sq(x: f32) -> f32 {
    let s = min(x, 4.0);
    let a = 0.4 * s - 1.0;
    let b = 0.25 * s - 1.0;
    return (1.5625 * a * a - 0.5625) * (b * b);
}

// The last picture at a place between its samples, no brighter or darker than those around.
fn before_at(to: vec2<f32>, large: vec2<i32>) -> vec4<f32> {
    let base = vec2<i32>(floor(to));
    let part = to - floor(to);
    var sum = vec4<f32>(0.0);
    var weights = 0.0;
    var least = vec4<f32>(1e30);
    var most = vec4<f32>(-1e30);
    let wx = vec4<f32>(lanczos2(-1.0 - part.x), lanczos2(-part.x), lanczos2(1.0 - part.x), lanczos2(2.0 - part.x));
    for (var y = -1; y <= 2; y = y + 1) {
        let wy = lanczos2(f32(y) - part.y);
        for (var x = -1; x <= 2; x = x + 1) {
            let c = textureLoad(before_t, held(base + vec2<i32>(x, y), large), 0);
            let w = wy * wx[x + 1];
            sum = sum + c * w;
            weights = weights + w;
            if (x >= 0 && x <= 1 && y >= 0 && y <= 1) {
                least = min(least, c);
                most = max(most, c);
            }
        }
    }
    return clamp(sum / weights, least, most);
}

fn small_over_large(a: f32, b: f32) -> f32 {
    let m = max(a, b);
    return select(0.0, min(a, b) / m, m > 0.0);
}

@compute @workgroup_size(8, 8)
fn accumulate(@builtin(global_invocation_id) id: vec3<u32>) {
    let large = large_size();
    let size = small_size();
    let p = vec2<i32>(id.xy);
    if (!within(p, large)) {
        return;
    }
    let scale = ratio();
    let jitter = f(35u).xy * f(9u).x;
    let place = vec2<f32>(p) * scale;              // in small samples, as if nothing had been aside
    let nearest = vec2<i32>(floor(place + 0.5));
    let texel = 1.0 / vec2<f32>(textureDimensions(ready_t));
    let drawn = (clamp(place - jitter, vec2<f32>(0.0), vec2<f32>(size) - 1.0) + 0.5) * texel;  // where that is in the small textures

    let by = textureLoad(near_t, held(nearest, size), 0).xy * f(35u).z;  // large samples
    let speed = length(by);
    let from_at = vec2<f32>(p) + by;
    let there = all(from_at >= vec2<f32>(0.0)) && all(from_at <= vec2<f32>(large) - 1.0);
    let fresh = !there || f(35u).w > 0.0;
    let clip = clamp(textureSampleLevel(ready_t, smooth_s, drawn, 0.0).a, 0.0, 1.0);
    let masks = textureSampleLevel(mask_t, smooth_s, drawn, 0.0).xy;

    // What came before
    var old = vec3<f32>(0.0);
    var restless = 0.0;
    var was_moving = false;
    var lock = vec2<f32>(0.0);
    var new_lock = false;
    if (!fresh) {
        let h = before_at(from_at, large);
        old = to_ycocg(h.rgb);
        restless = clamp(abs(h.a), 0.0, 1.0);
        was_moving = h.a < 0.0;
        let bit = u32(p.y * large.x + p.x);
        new_lock = (kept[bit / 32u] & (1u << (bit % 32u))) != 0u;
        lock = textureSampleLevel(lock_t, smooth_s, (from_at + 0.5) / vec2<f32>(textureDimensions(lock_t)), 0.0).xy;
    }
    var reactive = max(masks.x, restless);

    // Thin things are held on to until the light changes
    let light = textureSampleLevel(shade_t, smooth_s, clamp(place / 16.0, vec2<f32>(0.5), vec2<f32>(size) / 16.0 - 0.5) / vec2<f32>(textureDimensions(shade_t)), 0.0).x;
    if (lock.y == 0.0) {
        lock.y = light;
    }
    let change = 1.0 - small_over_large(lock.y, light);
    if (new_lock) {
        lock = vec2<f32>(select(1.0, 2.0, lock.x != 0.0), light);
    } else if (lock.x <= 1.0) {
        lock.y = mix(lock.y, light, 0.5);
    } else if (change > 0.1) {
        lock = vec2<f32>(0.0, light);
    }
    reactive = max(reactive, clamp((change - 0.1) * 10.0, 0.0, 1.0));
    lock.x = lock.x * (1.0 - reactive) * clamp(1.0 - masks.y, 0.0, 1.0) * select(0.0, 1.0, clip < 0.1);
    let keep = clamp(clamp(clamp(lock.x - 1.0, 0.0, 1.0) * 4.0, 0.0, 1.0) * small_over_large(lock.y, light), 0.0, 1.0);

    // This picture's samples around, and what range of colours they allow
    let offset = vec2<f32>(nearest) + jitter - place;  // from here to the nearest sample
    let first = select(vec2<i32>(-1), vec2<i32>(-2), offset > vec2<f32>(0.0));
    let flip = vec2<bool>(offset.x > 0.0, offset.y > 0.0);
    let kernel_new = max(reactive, select(0.0, 1.0, fresh));
    let bias_most = min(1.99, 1.0 / scale) * (1.0 - kernel_new);
    let bias_least = max(1.0, (1.0 + bias_most) * 0.3);
    let bias = mix(bias_most, bias_least, max(0.0, max(0.25 * clip, kernel_new)));
    let curve = mix(-2.0, -3.0, clamp(speed / 50.0, 0.0, 1.0));
    var sum = vec4<f32>(0.0);
    var box_sum = vec3<f32>(0.0);
    var box_sq = vec3<f32>(0.0);
    var box_weight = 0.0;
    var least = vec3<f32>(1e30);
    var most = vec3<f32>(-1e30);
    for (var row = 0; row < 3; row = row + 1) {
        for (var col = 0; col < 3; col = col + 1) {
            let o = first + vec2<i32>(select(col, 3 - col, flip.x), select(row, 3 - row, flip.y));
            let c = textureLoad(ready_t, held(nearest + o, size), 0).rgb;
            let d = offset + vec2<f32>(o);
            let b = d * bias;
            let w = select(0.0, lanczos2_sq(dot(b, b)), within(nearest + o, size));
            sum = sum + vec4<f32>(c * w, w);
            let bw = exp(curve * dot(d, d));
            box_sum = box_sum + c * bw;
            box_sq = box_sq + c * c * bw;
            box_weight = box_weight + bw;
            least = min(least, c);
            most = max(most, c);
        }
    }
    let middle = box_sum / box_weight;
    let spread = sqrt(abs(box_sq / box_weight - middle * middle));
    var weight = 0.0;
    var now = middle;
    if (sum.w > 1e-3) {
        now = clamp(sum.rgb / sum.w, least, most);
        weight = sum.w / 12.0;
    }

    // Brightness that comes and goes with the shift is no reason to forget
    let bright = round(middle.x * 255.0) / 255.0;
    var lumas = vec4<f32>(0.0);
    if (max(max(clip, masks.y), change) < 0.1 && !fresh) {
        lumas = textureSampleLevel(lumas_t, smooth_s, (from_at + 0.5) / vec2<f32>(textureDimensions(lumas_t)), 0.0);
    }
    var unsteady = 0.0;
    let d0 = bright - lumas.x;
    var lowest = abs(d0);
    if (lowest >= 1.0 / 255.0) {
        for (var i = 1; i < 4; i = i + 1) {
            let d = bright - lumas[i];
            if (sign(d) == sign(d0)) {
                lowest = min(lowest, abs(d));
            }
        }
        let boxed = pow(clamp(spread.x / 0.1, 0.0, 1.0), 6.0);
        unsteady = select(0.0, 1.0, lowest != abs(d0) && boxed > 1.0 / 255.0) * (1.0 - max(masks.y, pow(reactive, 1.0 / 6.0)));
    }
    let shifted = vec4<f32>(bright, lumas.xyz);
    unsteady = unsteady * select(0.0, 1.0, shifted.w != 0.0);
    textureStore(out_c, p, shifted);

    // How much the past is worth, and both together
    var result = now;
    var taken = 1.0;
    if (!fresh) {
        var past = (1.0 - reactive) * (1.0 - clip);
        past = min(past, mix(past, weight * 10.0, max(select(0.0, 1.0, was_moving), clamp(speed * 10.0, 0.0, 1.0))));
        past = min(past, mix(past, weight, clamp(speed / 20.0, 0.0, 1.0)));
        let reach = mix(clamp(pow(1.0 / (scale * scale), 3.0), 4.0, 20.0), 1.0, max(clip, max(masks.y, clamp(speed / 20.0, 0.0, 1.0))));
        let low = max(least, middle - spread * reach);
        let high = min(most, middle + spread * reach);
        if (any(old < low) || any(old > high)) {
            let trust = clamp(max(unsteady, keep) * (1.0 - sqrt(masks.x)), 0.0, 1.0);
            old = mix(clamp(old, low, high), old, trust);
            past = mix(min(past, mix(0.4, 0.1, clamp(speed, 0.0, 1.0))), past, trust);
        }
        taken = weight / max(1e-3, past + weight);
        result = mix(old, now, taken);
    }

    let next_at = vec2<f32>(p) - by;
    if (any(next_at < vec2<f32>(0.0)) || any(next_at > vec2<f32>(large) - 1.0)) {
        lock.x = 0.0;
    } else {
        lock.x = max(0.0, lock.x - weight / (f(36u).z * 0.74 / 12.0));
    }
    textureStore(out_b, p, vec4<f32>(lock, 0.0, 0.0));

    var restless_now = min(0.99, reactive);
    restless_now = max(restless_now, mix(restless_now, 0.4, clamp(speed, 0.0, 1.0)));
    restless_now = max(restless_now * restless_now, max(clip * 0.1, masks.x));
    if (fresh) {
        restless_now = 1.0;
    }
    if (speed * 10.0 >= 1.0) {
        restless_now = -max(1e-3, restless_now);
    }
    if (f(28u).w > 0.0) {  // (PS2_FX_SHOW: movement, how much of it is new, how much was hidden)
        textureStore(out_a, p, vec4<f32>(speed / 4.0, taken, clip, restless_now));
        return;
    }
    textureStore(out_a, p, vec4<f32>(clamp(to_rgb(result), vec3<f32>(0.0), vec3<f32>(1.0)), restless_now));
}

// --- sharpened a little (RCAS, from FSR 1), at the size of the game's own detail

@compute @workgroup_size(8, 8)
fn sharpen(@builtin(global_invocation_id) id: vec3<u32>) {
    let large = large_size();
    let p = vec2<i32>(id.xy);
    if (!within(p, large)) {
        return;
    }
    let e = textureLoad(color_t, p, 0).rgb;
    let b = textureLoad(color_t, held(p + vec2<i32>(0, -1), large), 0).rgb;
    let d = textureLoad(color_t, held(p + vec2<i32>(-1, 0), large), 0).rgb;
    let g = textureLoad(color_t, held(p + vec2<i32>(1, 0), large), 0).rgb;
    let h = textureLoad(color_t, held(p + vec2<i32>(0, 1), large), 0).rgb;
    let low = min(min(b, d), min(g, h));
    let high = max(max(b, d), max(g, h));
    let hit_low = min(low, e) / (4.0 * max(high, vec3<f32>(1e-4)));
    let hit_high = (1.0 - max(high, e)) / min(4.0 * low - 4.0, vec3<f32>(-1e-4));
    let lobes = max(-hit_low, hit_high);
    let lobe = max(-0.1875, min(max(lobes.r, max(lobes.g, lobes.b)), 0.0)) * f(36u).w;
    // (the frame's alpha is the game's: it reads it later on)
    let alpha = textureLoad(before_t, held(vec2<i32>(vec2<f32>(p) * ratio()), small_size()), 0).a;
    textureStore(out_a, p, vec4<f32>((lobe * (b + d + g + h) + e) / (4.0 * lobe + 1.0), alpha));
}

// --- for DLSS instead of all the others but the last (dlss.inl): the small picture, how each sample has moved, in
// samples, and how near it is. before_t: the picture DLSS writes next, looked at so that it is in the right state.

@compute @workgroup_size(8, 8)
fn hand(@builtin(global_invocation_id) id: vec3<u32>) {
    let size = small_size();
    let p = vec2<i32>(id.xy);
    if (!within(p, size)) {
        return;
    }
    let w = far_at(p);
    let keep = textureLoad(before_t, vec2<i32>(0), 0).r * 0.0;
    textureStore(out_a, p, vec4<f32>(clamp(color_at(p, size), vec3<f32>(0.0), vec3<f32>(1.0)), 1.0));
    textureStore(out_b, p, vec4<f32>(moved(p, w) * f(9u).x, keep, 0.0));
    textureStore(out_e, p, vec4<f32>(clamp(10.0 * f(10u).z / w, 0.0, 1.0), 0.0, 0.0, 0.0));
}
