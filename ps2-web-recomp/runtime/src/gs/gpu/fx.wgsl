// The effects of the second GRAPHICS page (settings_lists.hpp Effect), put on a battle's picture when
// the map, the people and the sparks are drawn and the HUD is not (fx.inl calls these in order; an
// effect that is off is left out). They have the picture, the depth under it and the game's camera,
// from which every pixel's place in the world follows, and the soldiers' triangles for the shadows.
//
// A field is 224 lines high, so a pixel is higher than wide: f(30).w times.

struct Fx {
    v: array<vec4<f32>, 40>,
}

@group(0) @binding(0) var<uniform> fx: Fx;
@group(0) @binding(1) var smooth_s: sampler;
@group(0) @binding(2) var t0: texture_2d<f32>;
@group(0) @binding(3) var t1: texture_2d<f32>;
@group(0) @binding(4) var t2: texture_2d<f32>;
@group(0) @binding(5) var depth_t: texture_depth_2d;
@group(0) @binding(6) var shadow_t: texture_depth_2d;
@group(0) @binding(7) var shadow_s: sampler_comparison;
@group(0) @binding(8) var out16: texture_storage_2d<rgba16float, write>;
@group(0) @binding(9) var out8: texture_storage_2d<rgba8unorm, write>;
@group(0) @binding(10) var people_t: texture_2d<f32>;

// fx.v, in fx.inl's order: 0-3 screen to world; 4-7 last frame's world to screen; 8 size and 1 / size;
// 9 samples a pixel, XYOFFSET, time; 10 depth: A, B, |forward|, what a z of 1.0 stands for; 11 camera;
// 12 the light's way, shadow strength; 13-21 world to shadow map, three rows a cascade; 22 cascades,
// 1 / map size, softness, taps; 23 shade strength, its reach, its samples, far end of the shadows;
// 24 glow: strength, from; brightness (a power), -; 25 far blur: sharp up to, full from there, how much; 26 motion blur,
// haze, its height, sharpening; 27 the fog's colour, corners; 28 grain, colours, smooth edges, test;
// 29 the view's box; 30 forward, a pixel's height by its width; 31 the player's place, if known;
// 32 the cascades' reach; 33 pixels a unit of the world at depth 1, across and down; 34 lighting on
// people, the main light's colour; 35, 36: the upscaler's (fsr.wgsl), 35's first two how far aside the picture is drawn.
fn f(i: u32) -> vec4<f32> {
    return fx.v[i];
}

fn inside(id: vec2<u32>, size: vec2<u32>) -> bool {
    return id.x < size.x && id.y < size.y;
}

// How far a sample is, as the camera's w: the z buffer holds A + B / w, cut off to an integer.
fn far_at(p: vec2<i32>) -> f32 {
    let q = clamp(p, vec2<i32>(f(29u).xy), vec2<i32>(f(29u).zw));
    let z = textureLoad(depth_t, q, 0) * f(10u).w;
    return f(10u).y / (z + 0.5 - f(10u).x);
}

// Nothing was drawn there, or too far off to tell (the z buffer is at its last steps).
fn is_sky(w: f32) -> bool {
    return w > f(10u).y / (3.0 - f(10u).x);
}

fn world_at(p: vec2<f32>, w: f32) -> vec3<f32> {
    let x = p.x / f(9u).x + f(9u).y;
    let y = p.y / f(9u).x + f(9u).z;
    return w * (x * f(0u).xyz + y * f(1u).xyz + f(10u).x * f(2u).xyz + f(3u).xyz) + f(10u).y * f(2u).xyz;
}

fn noise(p: vec2<f32>) -> f32 {
    return fract(52.9829189 * fract(dot(p, vec2<f32>(0.06711056, 0.00583715))));
}

fn luma(c: vec3<f32>) -> f32 {
    return dot(c, vec3<f32>(0.299, 0.587, 0.114));
}

// --- shadows: the soldiers as the light sees them

struct Words {
    v: array<vec4<u32>, 16>,
}

@group(1) @binding(0) var<uniform> batch: Words;  // hw.wgsl's parameters
@group(1) @binding(1) var<storage, read> data: array<u32>;
@group(1) @binding(2) var<storage, read> skinned: array<u32>;
@group(1) @binding(3) var<storage, read> normals: array<u32>;

const SKIN_BASE: u32 = 805306368u;

// Vertices as hw.wgsl's vs_tri takes them; instance: the cascade. A vertex's place in the world comes
// back from its place on the screen, which holds it to a tenth of a unit across and a unit or two along.
@vertex
fn vs_shadow(@builtin(vertex_index) i: u32, @builtin(instance_index) cascade: u32) -> @builtin(position) vec4<f32> {
    var x: f32;
    var y: f32;
    var z: f32;
    if (i >= SKIN_BASE) {
        let last = (i - SKIN_BASE) / 3u * 8u;
        if ((skinned[last + 7u] >> 31u) == 0u) {
            return vec4<f32>(0.0, 0.0, 0.0, 1.0);
        }
        let v = last - (2u - i % 3u) * 8u;
        x = bitcast<f32>(skinned[v]);
        y = bitcast<f32>(skinned[v + 1u]);
        z = f32(skinned[v + 2u]);
    } else {
        let first = data[batch.v[0].y + i / 3u];
        let v = batch.v[0].x + (first + i % 3u) * 8u;
        x = bitcast<f32>(data[v]);
        y = bitcast<f32>(data[v + 1u]);
        z = f32(data[v + 2u]);
    }
    let w = f(10u).y / (z + 0.5 - f(10u).x);
    let at = vec4<f32>(world_at((vec2<f32>(x, y) - f(35u).xy) * f(9u).x, w), 1.0);
    let row = 13u + cascade * 3u;
    return vec4<f32>(dot(f(row), at), dot(f(row + 1u), at), clamp(dot(f(row + 2u), at), 0.0, 1.0), 1.0);
}

// --- the soldiers once more, for which way each of their pixels faces

struct Facing {
    @builtin(position) at: vec4<f32>,
    @location(0) @interpolate(linear) normal: vec3<f32>,
    @location(1) @interpolate(linear) z: f32,
}

@vertex
fn vs_facing(@builtin(vertex_index) i: u32) -> Facing {
    var out: Facing;
    out.at = vec4<f32>(0.0, 0.0, 0.5, 1.0);
    let end = (i - SKIN_BASE) / 3u;
    if (i < SKIN_BASE || (skinned[end * 8u + 7u] >> 31u) == 0u) {
        return out;
    }
    let k = end - (2u - i % 3u);
    let at = (vec2<f32>(bitcast<f32>(skinned[k * 8u]), bitcast<f32>(skinned[k * 8u + 1u])) - f(35u).xy) * f(9u).x + 0.5;
    out.at = vec4<f32>(at.x / f32(batch.v[0].w) * 2.0 - 1.0, 1.0 - at.y / f32(batch.v[1].x) * 2.0, 0.5, 1.0);
    out.normal = unpack4x8snorm(normals[k]).xyz;
    out.z = f32(skinned[k * 8u + 2u]);
    return out;
}

// --- and once more under the upscaler, for how each of their pixels has moved (fsr.wgsl)

@group(1) @binding(4) var<storage, read> before: array<u32>;  // skinned, the frame before

struct Moved {
    @builtin(position) at: vec4<f32>,
    @location(0) @interpolate(linear) by: vec2<f32>,
    @location(1) @interpolate(linear) z: f32,
    @location(2) @interpolate(flat) known: u32,
}

@vertex
fn vs_moved(@builtin(vertex_index) i: u32) -> Moved {
    var out: Moved;
    out.at = vec4<f32>(0.0, 0.0, 0.5, 1.0);
    if (i < SKIN_BASE) {  // from a packet: nothing is known of its past
        let v = batch.v[0].x + (data[batch.v[0].y + i / 3u] + i % 3u) * 8u;
        let at = (vec2<f32>(bitcast<f32>(data[v]), bitcast<f32>(data[v + 1u])) - f(35u).xy) * f(9u).x + 0.5;
        out.at = vec4<f32>(at.x / f32(batch.v[0].w) * 2.0 - 1.0, 1.0 - at.y / f32(batch.v[1].x) * 2.0, 0.5, 1.0);
        out.z = f32(data[v + 2u]);
        return out;
    }
    let end = (i - SKIN_BASE) / 3u;
    if ((skinned[end * 8u + 7u] >> 31u) == 0u) {
        return out;
    }
    let k = end - (2u - i % 3u);
    let place = vec2<f32>(bitcast<f32>(skinned[k * 8u]), bitcast<f32>(skinned[k * 8u + 1u]));
    let at = (place - f(35u).xy) * f(9u).x + 0.5;
    out.at = vec4<f32>(at.x / f32(batch.v[0].w) * 2.0 - 1.0, 1.0 - at.y / f32(batch.v[1].x) * 2.0, 0.5, 1.0);
    out.z = f32(skinned[k * 8u + 2u]);
    // Which look the vertex is of: the last in gpu.cpp's table (moved_people) that begins at or ahead of it.
    let table = u32(f(37u).x);
    var low = 0u;
    var high = u32(f(37u).y);
    while (high - low > 1u) {
        let middle = (low + high) / 2u;
        if (data[table + middle * 2u] <= end) {
            low = middle;
        } else {
            high = middle;
        }
    }
    let first = data[table + low * 2u];
    let was = data[table + low * 2u + 1u];
    if (was != 0xFFFFFFFFu && first <= end) {
        let v = (was + k - first) * 8u;
        out.by = vec2<f32>(bitcast<f32>(before[v]), bitcast<f32>(before[v + 1u])) - place;
        out.known = 1u;
    }
    return out;
}

@fragment
fn fs_moved(in: Moved) -> @location(0) vec4<f32> {
    let seen = textureLoad(depth_t, vec2<i32>(in.at.xy), 0) * f(10u).w;
    if (abs(seen - floor(max(in.z + 0.002, 0.0))) > 1.5) {
        discard;
    }
    // (somebody new: as the ground beneath, and little of the past)
    if (in.known == 0u || max(abs(in.by.x), abs(in.by.y)) > 200.0) {
        return vec4<f32>(0.0, 0.0, 0.8, 0.0);
    }
    return vec4<f32>(in.by, 0.0, 1.0);
}

// Only where this is what is seen: the depth is the picture's.
@fragment
fn fs_facing(in: Facing) -> @location(0) vec4<f32> {
    let seen = textureLoad(depth_t, vec2<i32>(in.at.xy), 0) * f(10u).w;
    if (abs(seen - floor(max(in.z + 0.002, 0.0))) > 1.5) {
        discard;
    }
    return vec4<f32>(normalize(in.normal + vec3<f32>(0.0, -1e-4, 0.0)) * 0.5 + 0.5, 1.0);
}

fn golden(i: f32, n: f32, turn: f32) -> vec2<f32> {
    let a = i * 2.39996323 + turn;
    return vec2<f32>(cos(a), sin(a)) * sqrt((i + 0.5) / n);
}

// How much of the light reaches a place: 1 all of it.
fn light_at(place: vec3<f32>, normal: vec3<f32>, pixel: vec2<f32>) -> f32 {
    let n = u32(f(22u).x);
    let texel = f(22u).y;
    for (var c = 0u; c < n; c = c + 1u) {
        let row = 13u + c * 3u;
        let reach = f(32u)[c];
        // A step off the surface, by the size of a texel there: a surface must not shade itself.
        let p = vec4<f32>(place + normal * (1.0 + reach * texel * 2.5), 1.0);
        let at = vec3<f32>(dot(f(row), p), dot(f(row + 1u), p), dot(f(row + 2u), p));
        if (max(abs(at.x), abs(at.y)) > 0.96) {
            continue;
        }
        let uv = vec2<f32>(at.x * 0.5 + 0.5, 0.5 - at.y * 0.5);
        let bias = 0.0006 + reach * 2.0e-7;
        let turn = noise(pixel) * 6.2831853;
        let taps = f(22u).w;
        var radius = f(22u).z * texel * 900.0 / reach;
        if (taps > 12.0) {
            // The further what casts it, the softer the shadow.
            var sum = 0.0;
            var count = 0.0;
            for (var i = 0.0; i < 8.0; i = i + 1.0) {
                let o = uv + golden(i, 8.0, turn) * radius * 3.0;
                let size = 1.0 / texel;
                let q = vec2<i32>(vec2<f32>((clamp(o.x, 0.001, 0.999) + f32(c)) * size, clamp(o.y, 0.001, 0.999) * size));
                let d = textureLoad(shadow_t, q, 0);
                if (d < at.z - bias) {
                    sum = sum + d;
                    count = count + 1.0;
                }
            }
            if (count == 0.0) {
                return 1.0;
            }
            radius = radius * clamp((at.z - sum / count) * 60.0, 0.35, 3.0);
        }
        var lit = 0.0;
        for (var i = 0.0; i < taps; i = i + 1.0) {
            let o = clamp(uv + golden(i, taps, turn) * radius, vec2<f32>(0.001), vec2<f32>(0.999));
            lit = lit + textureSampleCompareLevel(shadow_t, shadow_s, vec2<f32>((o.x + f32(c)) / f32(n), o.y), at.z - bias);
        }
        lit = lit / taps;
        if (c + 1u == n) {
            lit = mix(lit, 1.0, smoothstep(0.75, 0.96, max(abs(at.x), abs(at.y))));
        }
        return lit;
    }
    return 1.0;
}

// --- depth and normals at half size, and the shade where things meet

@compute @workgroup_size(8, 8)
fn prep(@builtin(global_invocation_id) id: vec3<u32>) {
    if (!inside(id.xy, textureDimensions(out16))) {
        return;
    }
    let p = vec2<i32>(id.xy) * 2;
    let w = far_at(p);
    // The nearer neighbour on each side, so that an edge does not tilt what is beside it.
    let l = far_at(p - vec2<i32>(2, 0));
    let r = far_at(p + vec2<i32>(2, 0));
    let u = far_at(p - vec2<i32>(0, 2));
    let d = far_at(p + vec2<i32>(0, 2));
    let here = world_at(vec2<f32>(p), w);
    var dx: vec3<f32>;
    var dy: vec3<f32>;
    if (abs(l - w) < abs(r - w)) {
        dx = here - world_at(vec2<f32>(p - vec2<i32>(2, 0)), l);
    } else {
        dx = world_at(vec2<f32>(p + vec2<i32>(2, 0)), r) - here;
    }
    if (abs(u - w) < abs(d - w)) {
        dy = here - world_at(vec2<f32>(p - vec2<i32>(0, 2)), u);
    } else {
        dy = world_at(vec2<f32>(p + vec2<i32>(0, 2)), d) - here;
    }
    var n = cross(dy, dx);
    let size = length(n);
    n = select(-f(30u).xyz, n / size, size > 1e-6);
    if (dot(n, here - f(11u).xyz) > 0.0) {
        n = -n;
    }
    textureStore(out16, id.xy, vec4<f32>(n, w));
}

@compute @workgroup_size(8, 8)
fn shade(@builtin(global_invocation_id) id: vec3<u32>) {
    let size = textureDimensions(out16);
    if (!inside(id.xy, size)) {
        return;
    }
    let nd = textureLoad(t1, id.xy, 0);
    let p = vec2<i32>(id.xy) * 2;
    let w = far_at(p);
    if (is_sky(w) || w > 5200.0) {
        textureStore(out16, id.xy, vec4<f32>(1.0));
        return;
    }
    let here = world_at(vec2<f32>(p), w);
    let reach = f(23u).y;
    let spread = f(33u).xy * f(9u).x * reach / w;
    let count = f(23u).z;
    let turn = noise(vec2<f32>(id.xy)) * 6.2831853;
    var sum = 0.0;
    for (var i = 0.0; i < count; i = i + 1.0) {
        let q = p + vec2<i32>(golden(i, count, turn) * max(spread, vec2<f32>(3.0, 3.0)));
        let v = world_at(vec2<f32>(q), far_at(q)) - here;
        let d2 = dot(v, v);
        let near = max(1.0 - d2 / (reach * reach), 0.0);
        sum = sum + near * near * max(dot(v, nd.xyz) - 1.5 - w * 0.0015, 0.0) / (sqrt(d2) + 2.0);
    }
    let dark = clamp(sum * 3.2 / count, 0.0, 1.0);
    textureStore(out16, id.xy, vec4<f32>(1.0 - dark * (1.0 - smoothstep(3200.0, 5200.0, w)), 0.0, 0.0, 1.0));
}

fn blurred(id: vec2<u32>, step: vec2<i32>) -> f32 {
    let size = vec2<i32>(textureDimensions(t0));
    let p = vec2<i32>(id);
    let w = textureLoad(t1, p, 0).w;
    var sum = textureLoad(t0, p, 0).x;
    var weight = 1.0;
    for (var i = -3; i <= 3; i = i + 1) {
        if (i == 0) {
            continue;
        }
        let q = clamp(p + step * i, vec2<i32>(0), size - 1);
        let k = exp(-f32(i * i) * 0.14) * max(1.0 - abs(textureLoad(t1, q, 0).w - w) / (4.0 + w * 0.02), 0.0);
        sum = sum + textureLoad(t0, q, 0).x * k;
        weight = weight + k;
    }
    return sum / weight;
}

@compute @workgroup_size(8, 8)
fn blur_x(@builtin(global_invocation_id) id: vec3<u32>) {
    if (inside(id.xy, textureDimensions(out16))) {
        textureStore(out16, id.xy, vec4<f32>(blurred(id.xy, vec2<i32>(1, 0)), 0.0, 0.0, 1.0));
    }
}

@compute @workgroup_size(8, 8)
fn blur_y(@builtin(global_invocation_id) id: vec3<u32>) {
    if (inside(id.xy, textureDimensions(out16))) {
        textureStore(out16, id.xy, vec4<f32>(blurred(id.xy, vec2<i32>(0, 1)), 0.0, 0.0, 1.0));
    }
}

// --- light: shadows, shade and haze on the picture (t0 the picture, t1 the shade, t2 normals)

@compute @workgroup_size(8, 8)
fn light(@builtin(global_invocation_id) id: vec3<u32>) {
    let size = textureDimensions(out16);
    if (!inside(id.xy, size)) {
        return;
    }
    let p = vec2<i32>(id.xy);
    let pixel = textureLoad(t0, p, 0);
    var c = pixel.rgb;
    let w = far_at(p);
    let sky = is_sky(w);
    let place = world_at(vec2<f32>(p), w);
    let away = w / f(10u).z;
    let uv = (vec2<f32>(p) + 0.5) * f(8u).zw;
    if (!sky && (f(12u).w > 0.0 || f(34u).x > 0.0)) {
        let g = textureLoad(people_t, p, 0);
        let person = g.a > 0.5;
        var n = textureSampleLevel(t2, smooth_s, uv, 0.0).xyz;
        if (person) {
            n = g.xyz * 2.0 - 1.0;
        }
        n = normalize(n + vec3<f32>(0.0, -0.001, 0.0));
        let toward = dot(n, -f(12u).xyz);
        var lit = 1.0;
        if (f(12u).w > 0.0 && away < f(23u).w) {
            // What turns away from the light is in its own shadow already, as the game lights it.
            // Far off, people's shadows on themselves are smaller than a pixel: only those on the ground stay.
            let facing = smoothstep(-0.05, 0.35, toward) * select(1.0, 1.0 - smoothstep(1400.0, 3000.0, away), person);
            if (facing > 0.0) {
                lit = light_at(place, n, vec2<f32>(p));
                c = c * (1.0 - f(12u).w * facing * (1.0 - lit));
            }
        }
        let much = f(34u).x;
        if (person && much > 0.0) {
            // The game lights a corner of each triangle at a time; this shapes it by the pixel, with a
            // light edge from the sky behind and, at Rich, the shine of armour.
            let v = normalize(f(11u).xyz - place);
            let near = 1.0 - smoothstep(1800.0, 4200.0, away);  // (far off a person is a few pixels, and this would glitter)
            c = c * mix(1.0, 0.76 + 0.50 * smoothstep(-0.35, 0.95, toward), (0.5 + 0.5 * (much - 1.0)) * near);
            let edge = pow(1.0 - clamp(dot(n, v), 0.0, 1.0), 3.0) * (0.35 + 0.65 * clamp(0.5 - n.y * 0.5, 0.0, 1.0)) * mix(0.4, 1.0, lit);
            c = c + (c * 1.1 + 0.03) * edge * (0.35 + 0.35 * much) * (f(34u).yzw * 0.6 + 0.4) * near;
            if (much > 1.0 && toward > 0.0) {
                let shine = pow(max(dot(n, normalize(v - f(12u).xyz)), 0.0), 26.0) * lit * near;
                c = c + f(34u).yzw * shine * (luma(pixel.rgb) * 0.95 + 0.02);
            }
        }
        // (Only people: how a roof or a wall leans would have to come from the depth, whose steps are too
        // coarse for it. The stripes that gave crawled over the huts of Chang Ban as the camera moved.)
    }
    if (f(23u).x > 0.0) {
        c = c * mix(1.0, textureSampleLevel(t1, smooth_s, uv, 0.0).x, f(23u).x);
    }
    if (f(26u).y > 0.0) {
        // Mist: thicker near the ground (the world's y points down) and with every step of the way.
        let height = max((f(31u).y - place.y), 0.0);
        let low = select(exp(-height / f(26u).z), 0.35, sky);
        let thick = (1.0 - exp(-max(away - 250.0, 0.0) * f(26u).y)) * mix(0.3, 1.0, low);
        let mist = f(27u).rgb * 0.75 + vec3<f32>(0.10, 0.11, 0.13);
        c = mix(c, mist, clamp(thick, 0.0, 0.85));
    }
    if (f(28u).w > 0.0) {
        c = vec3<f32>(0.5 * (luma(c) + 0.02) / (luma(pixel.rgb) + 0.02));  // (PS2_FX_SHOW: only what this does)
    }
    textureStore(out16, p, vec4<f32>(c, pixel.a));
}

// --- motion blur: along the way each pixel has come since the last frame, as the camera moved

@compute @workgroup_size(8, 8)
fn motion(@builtin(global_invocation_id) id: vec3<u32>) {
    if (!inside(id.xy, textureDimensions(out16))) {
        return;
    }
    let p = vec2<i32>(id.xy);
    let first = textureLoad(t0, p, 0);
    let w = far_at(p);
    let at = vec4<f32>(world_at(vec2<f32>(p), w), 1.0);
    let before = at.x * f(4u) + at.y * f(5u) + at.z * f(6u) + f(7u);
    var trail = vec2<f32>(0.0);
    if (before.w > 1.0) {
        trail = (vec2<f32>(p) - (before.xy / before.w - f(9u).yz) * f(9u).x) * f(26u).x;
    }
    let most = f(8u).y * 0.05;
    let far = length(trail);
    trail = trail * min(1.0, most / max(far, 1e-3));
    if (far < 1.0) {
        textureStore(out16, p, first);
        return;
    }
    // The player is what the eye follows: what is nearer than a little behind them stays sharp.
    let keep = 1.0 - smoothstep(0.75, 1.5, w / max(f(25u).w, 1.0));
    var sum = first.rgb;
    let start = noise(vec2<f32>(p)) - 0.5;
    for (var i = 1.0; i <= 8.0; i = i + 1.0) {
        let q = (vec2<f32>(p) + 0.5 - trail * ((i + start) / 8.0) * (1.0 - keep * 0.85)) * f(8u).zw;
        sum = sum + textureSampleLevel(t0, smooth_s, q, 0.0).rgb;
    }
    textureStore(out16, p, vec4<f32>(sum / 9.0, first.a));
}

// --- far blur

fn unsharp(w: f32) -> f32 {
    return smoothstep(0.0, 1.0, (w - f(25u).x) / f(25u).y);
}

@compute @workgroup_size(8, 8)
fn blur_down(@builtin(global_invocation_id) id: vec3<u32>) {
    if (!inside(id.xy, textureDimensions(out16))) {
        return;
    }
    let p = vec2<i32>(id.xy) * 2;
    let uv = (vec2<f32>(p) + 1.0) * f(8u).zw;
    textureStore(out16, id.xy, vec4<f32>(textureSampleLevel(t0, smooth_s, uv, 0.0).rgb, unsharp(far_at(p))));
}

@compute @workgroup_size(8, 8)
fn blur_disc(@builtin(global_invocation_id) id: vec3<u32>) {
    let size = vec2<f32>(textureDimensions(out16));
    if (!inside(id.xy, textureDimensions(out16))) {
        return;
    }
    let uv = (vec2<f32>(id.xy) + 0.5) / size;
    let mid = textureLoad(t0, id.xy, 0);
    let radius = vec2<f32>(f(30u).w, 1.0) / size * f(25u).z * f(8u).y * 0.5;
    var sum = mid.rgb;
    var weight = 1.0;
    let turn = noise(vec2<f32>(id.xy)) * 6.2831853;
    for (var i = 0.0; i < 28.0; i = i + 1.0) {
        let o = golden(i, 28.0, turn);
        let s = textureSampleLevel(t0, smooth_s, uv + o * radius * max(mid.a, 0.05), 0.0);
        // What is sharp does not run into what is not.
        let k = smoothstep(0.0, 0.25, s.a);
        sum = sum + s.rgb * k;
        weight = weight + k;
    }
    textureStore(out16, id.xy, vec4<f32>(sum / weight, mid.a));
}

@compute @workgroup_size(8, 8)
fn blur_mix(@builtin(global_invocation_id) id: vec3<u32>) {
    if (!inside(id.xy, textureDimensions(out16))) {
        return;
    }
    let p = vec2<i32>(id.xy);
    let sharp = textureLoad(t0, p, 0);
    let soft = textureSampleLevel(t1, smooth_s, (vec2<f32>(p) + 0.5) * f(8u).zw, 0.0).rgb;
    textureStore(out16, p, vec4<f32>(mix(sharp.rgb, soft, clamp(unsharp(far_at(p)) * 2.0, 0.0, 1.0)), sharp.a));
}

// --- glow

fn box_down(uv: vec2<f32>, texel: vec2<f32>) -> vec3<f32> {
    return (textureSampleLevel(t0, smooth_s, uv + texel * vec2<f32>(-1.0, -1.0), 0.0).rgb + textureSampleLevel(t0, smooth_s, uv + texel * vec2<f32>(1.0, -1.0), 0.0).rgb +
            textureSampleLevel(t0, smooth_s, uv + texel * vec2<f32>(-1.0, 1.0), 0.0).rgb + textureSampleLevel(t0, smooth_s, uv + texel * vec2<f32>(1.0, 1.0), 0.0).rgb) * 0.25;
}

@compute @workgroup_size(8, 8)
fn glow_first(@builtin(global_invocation_id) id: vec3<u32>) {
    let size = textureDimensions(out16);
    if (!inside(id.xy, size)) {
        return;
    }
    let c = box_down((vec2<f32>(id.xy) + 0.5) / vec2<f32>(size), 0.5 / vec2<f32>(textureDimensions(t0)));
    let top = max(max(c.r, c.g), c.b);
    let over = max(top - f(24u).y, 0.0);
    textureStore(out16, id.xy, vec4<f32>(c * (over * over / (over + 0.15)) / max(top, 1e-3), 1.0));
}

@compute @workgroup_size(8, 8)
fn glow_down(@builtin(global_invocation_id) id: vec3<u32>) {
    let size = textureDimensions(out16);
    if (inside(id.xy, size)) {
        textureStore(out16, id.xy, vec4<f32>(box_down((vec2<f32>(id.xy) + 0.5) / vec2<f32>(size), 1.0 / vec2<f32>(textureDimensions(t0))), 1.0));
    }
}

// t0 the smaller, already added up; t1 the one of this size.
@compute @workgroup_size(8, 8)
fn glow_up(@builtin(global_invocation_id) id: vec3<u32>) {
    let size = textureDimensions(out16);
    if (inside(id.xy, size)) {
        let low = box_down((vec2<f32>(id.xy) + 0.5) / vec2<f32>(size), 0.75 / vec2<f32>(textureDimensions(t0)));
        textureStore(out16, id.xy, vec4<f32>(textureLoad(t1, id.xy, 0).rgb + low * 0.85, 1.0));
    }
}

// --- colours, corners and grain (t1 the glow)

fn graded(c0: vec3<f32>) -> vec3<f32> {
    var c = c0;
    let grey = luma(c);
    switch u32(f(28u).y) {
        case 1u {  // vivid
            c = mix(vec3<f32>(grey), c, 1.34);
            c = max(c, vec3<f32>(0.0));
            c = mix(c, c * c * (3.0 - 2.0 * c), 0.35) + 0.12 * c * (1.0 - c);  // (deeper, but not darker)
        }
        case 2u {  // warm
            c = mix(vec3<f32>(grey), c, 1.12) * vec3<f32>(1.10, 1.01, 0.86);
        }
        case 3u {  // cold
            c = mix(vec3<f32>(grey), c, 1.05) * vec3<f32>(0.88, 0.99, 1.14);
        }
        case 4u {  // film: blue-green shadows, orange lights, soft ends
            c = mix(vec3<f32>(grey), c, 0.95);
            c = c * mix(vec3<f32>(0.86, 1.00, 1.12), vec3<f32>(1.12, 1.02, 0.88), smoothstep(0.12, 0.7, grey));
            c = mix(c, c * c * (3.0 - 2.0 * c), 0.55) * 0.97 + 0.012;
        }
        case 5u {  // ink: faded, hard, on yellowed paper
            c = mix(vec3<f32>(grey), c, 0.42);
            c = mix(c, c * c * (3.0 - 2.0 * c), 0.8) * vec3<f32>(1.08, 1.03, 0.92);
        }
        case 6u {  // black and white
            let g = mix(grey, grey * grey * (3.0 - 2.0 * grey), 0.6);
            c = vec3<f32>(g * 1.05);
        }
        default {}
    }
    return c;
}

@compute @workgroup_size(8, 8)
fn grade(@builtin(global_invocation_id) id: vec3<u32>) {
    if (!inside(id.xy, textureDimensions(out8))) {
        return;
    }
    let p = vec2<i32>(id.xy);
    let pixel = textureLoad(t0, p, 0);
    let uv = (vec2<f32>(p) + 0.5) * f(8u).zw;
    var c = max(pixel.rgb, vec3<f32>(0.0));
    if (f(24u).x > 0.0) {
        let glow = textureSampleLevel(t1, smooth_s, uv, 0.0).rgb * f(24u).x;
        c = c + glow * (1.0 - min(c, vec3<f32>(1.0)) * 0.6);
    }
    c = graded(pow(min(c, vec3<f32>(1.0)), vec3<f32>(f(24u).z)));
    if (f(27u).w > 0.0) {
        let m = (vec2<f32>(p) - f(29u).xy) / max(f(29u).zw - f(29u).xy, vec2<f32>(1.0)) - 0.5;
        c = c * (1.0 - f(27u).w * smoothstep(0.12, 0.62, dot(m, m) * 1.6));
    }
    textureStore(out8, p, vec4<f32>(clamp(c, vec3<f32>(0.0), vec3<f32>(1.0)), pixel.a));
}

// --- edges, detail and grain, last of all

fn pick(p: vec2<i32>) -> vec3<f32> {
    return textureLoad(t0, clamp(p, vec2<i32>(f(29u).xy), vec2<i32>(f(29u).zw)), 0).rgb;
}

@compute @workgroup_size(8, 8)
fn finish(@builtin(global_invocation_id) id: vec3<u32>) {
    if (!inside(id.xy, textureDimensions(out8))) {
        return;
    }
    let p = vec2<i32>(id.xy);
    let pixel = textureLoad(t0, p, 0);
    var c = pixel.rgb;
    if (f(28u).z > 0.0) {
        // FXAA, the short form: blur along an edge, not across it.
        let nw = luma(pick(p + vec2<i32>(-1, -1)));
        let ne = luma(pick(p + vec2<i32>(1, -1)));
        let sw = luma(pick(p + vec2<i32>(-1, 1)));
        let se = luma(pick(p + vec2<i32>(1, 1)));
        let m = luma(c);
        let low = min(m, min(min(nw, ne), min(sw, se)));
        let high = max(m, max(max(nw, ne), max(sw, se)));
        if (high - low > max(0.04, high * 0.12)) {
            var dir = vec2<f32>(-((nw + ne) - (sw + se)), (nw + sw) - (ne + se));
            let least = 1.0 / (min(abs(dir.x), abs(dir.y)) + max((nw + ne + sw + se) * 0.03125, 0.0078125));
            dir = clamp(dir * least, vec2<f32>(-8.0), vec2<f32>(8.0)) * f(8u).zw;
            let uv = (vec2<f32>(p) + 0.5) * f(8u).zw;
            let a = 0.5 * (textureSampleLevel(t0, smooth_s, uv + dir * (1.0 / 3.0 - 0.5), 0.0).rgb + textureSampleLevel(t0, smooth_s, uv + dir * (2.0 / 3.0 - 0.5), 0.0).rgb);
            let b = a * 0.5 + 0.25 * (textureSampleLevel(t0, smooth_s, uv - dir * 0.5, 0.0).rgb + textureSampleLevel(t0, smooth_s, uv + dir * 0.5, 0.0).rgb);
            let lb = luma(b);
            c = select(b, a, lb < low || lb > high);
        }
    }
    if (f(26u).w > 0.0) {
        // Contrast-adaptive sharpening: less where the picture is already hard. Neighbours are a pixel of
        // the console's third away at high resolutions, or it would sharpen what no eye can see.
        let s = max(i32(f(9u).x) / 3, 1);
        let n = pick(p + vec2<i32>(0, -s));
        let e = pick(p + vec2<i32>(s, 0));
        let o = pick(p + vec2<i32>(0, s));
        let w = pick(p + vec2<i32>(-s, 0));
        let low = min(min(min(n, e), min(o, w)), c);
        let high = max(max(max(n, e), max(o, w)), c);
        let k = -sqrt(clamp(min(low, 1.0 - high) / max(high, vec3<f32>(1e-3)), vec3<f32>(0.0), vec3<f32>(1.0))) * f(26u).w;
        c = clamp((c + (n + e + o + w) * k) / (1.0 + 4.0 * k), vec3<f32>(0.0), vec3<f32>(1.0));
    }
    if (f(28u).x > 0.0) {
        let cell = floor(vec2<f32>(p) / max(f(9u).x * 0.5, 1.0));
        let g = fract(sin(dot(cell, vec2<f32>(12.9898, 78.233)) + f(9u).w * 1.7) * 43758.5453) - 0.5;
        c = clamp(c + g * f(28u).x * (1.0 - luma(c) * 0.6), vec3<f32>(0.0), vec3<f32>(1.0));
    }
    textureStore(out8, p, vec4<f32>(c, pixel.a));
}
