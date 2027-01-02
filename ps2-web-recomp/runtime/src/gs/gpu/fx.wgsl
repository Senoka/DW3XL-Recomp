// The effects of the second GRAPHICS page (settings_lists.hpp Effect), put on a battle's picture when
// the map, the people and the sparks are drawn and the HUD is not (fx.inl calls these in order; an
// effect that is off is left out). They have the picture, the depth under it and the game's camera,
// from which every pixel's place in the world follows, and the soldiers' triangles for the shadows.
//
// A field is 224 lines high, so a pixel is higher than wide: f(30).w times.

struct Fx {
    v: array<vec4<f32>, 44>,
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
// people, the main light's colour; 35, 36: the upscaler's (fsr.wgsl), 35's first two how far aside the picture is drawn;
// 38 weather: rain and snow (0 to 1), seconds, how much of it all; 39 embers, banks of fog, motes in the air, night (2: made of day); 40 the
// colour of all light together, skin; 41 metal, the wind across and along, cells to look through; 42 seconds, -, -,
// how strong the sunbeams are.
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
@group(1) @binding(2) var<storage, read> on_screen: array<u32>;  // three words a vertex (skin.wgsl)
@group(1) @binding(3) var<storage, read> normals: array<u32>;

const SKIN_BASE: u32 = 805306368u;
const SKIN_NUMBER: u32 = 134217727u;  // (the bit above it: hw.wgsl SKIN_NEAR)

// Here and below: a number from SKIN_BASE on is a vertex the card worked out, drawn by skin.wgsl's corners; the others are corners
// of the triangles of packets, as hw.wgsl's vs_tri takes them. Instance: the cascade. A vertex's place in the world comes
// back from its place on the screen, which holds it to a tenth of a unit across and a unit or two along.
@vertex
fn vs_shadow(@builtin(vertex_index) i: u32, @builtin(instance_index) cascade: u32) -> @builtin(position) vec4<f32> {
    var x: f32;
    var y: f32;
    var z: f32;
    if (i >= SKIN_BASE) {
        let v = ((i - SKIN_BASE) & SKIN_NUMBER) * 3u;
        x = bitcast<f32>(on_screen[v]);
        y = bitcast<f32>(on_screen[v + 1u]);
        z = f32(on_screen[v + 2u]);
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
    if (i < SKIN_BASE) {
        return out;
    }
    let k = (i - SKIN_BASE) & SKIN_NUMBER;
    let at = (vec2<f32>(bitcast<f32>(on_screen[k * 3u]), bitcast<f32>(on_screen[k * 3u + 1u])) - f(35u).xy) * f(9u).x + 0.5;
    out.at = vec4<f32>(at.x / f32(batch.v[0].w) * 2.0 - 1.0, 1.0 - at.y / f32(batch.v[1].x) * 2.0, 0.5, 1.0);
    out.normal = unpack4x8snorm(normals[k]).xyz;
    out.z = f32(on_screen[k * 3u + 2u]);
    return out;
}

// --- and once more under the upscaler, for how each of their pixels has moved (fsr.wgsl)

@group(1) @binding(4) var<storage, read> before: array<u32>;  // where each vertex was on the screen, the frame before (skin.wgsl on_screen)

struct Moved {
    @builtin(position) at: vec4<f32>,
    @location(0) @interpolate(linear) by: vec2<f32>,
    @location(1) @interpolate(linear) z: f32,
    @location(2) @interpolate(flat) known: u32,
}

@vertex
fn vs_moved(@builtin(vertex_index) i: u32) -> Moved {
    return moved_corner(i);
}

fn moved_corner(i: u32) -> Moved {
    var out: Moved;
    out.at = vec4<f32>(0.0, 0.0, 0.5, 1.0);
    if (i < SKIN_BASE) {  // from a packet: nothing is known of its past
        let v = batch.v[0].x + (data[batch.v[0].y + i / 3u] + i % 3u) * 8u;
        let at = (vec2<f32>(bitcast<f32>(data[v]), bitcast<f32>(data[v + 1u])) - f(35u).xy) * f(9u).x + 0.5;
        out.at = vec4<f32>(at.x / f32(batch.v[0].w) * 2.0 - 1.0, 1.0 - at.y / f32(batch.v[1].x) * 2.0, 0.5, 1.0);
        out.z = f32(data[v + 2u]);
        return out;
    }
    let k = (i - SKIN_BASE) & SKIN_NUMBER;
    let place = vec2<f32>(bitcast<f32>(on_screen[k * 3u]), bitcast<f32>(on_screen[k * 3u + 1u]));
    let at = (place - f(35u).xy) * f(9u).x + 0.5;
    out.at = vec4<f32>(at.x / f32(batch.v[0].w) * 2.0 - 1.0, 1.0 - at.y / f32(batch.v[1].x) * 2.0, 0.5, 1.0);
    out.z = f32(on_screen[k * 3u + 2u]);
    // Which look the vertex is of: the last in gpu.cpp's table (moved_people) that begins at or ahead of it.
    let table = u32(f(37u).x);
    var low = 0u;
    var high = u32(f(37u).y);
    while (high - low > 1u) {
        let middle = (low + high) / 2u;
        if (data[table + middle * 2u] <= k) {
            low = middle;
        } else {
            high = middle;
        }
    }
    let first = data[table + low * 2u];
    let was = select(data[table + low * 2u + 1u], first, f(37u).w > 0.0);  // (w: the last picture was of the same people, a moment ago)
    if (was != 0xFFFFFFFFu && first <= k) {
        let v = (was + k - first) * 3u;
        out.by = vec2<f32>(bitcast<f32>(before[v]), bitcast<f32>(before[v + 1u])) - place;
        out.known = 1u;
    }
    return out;
}

@fragment
fn fs_moved(in: Moved) -> @location(0) vec4<f32> {
    return moved_pixel(in);
}

fn moved_pixel(in: Moved) -> vec4<f32> {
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
    return facing_pixel(in);
}

fn facing_pixel(in: Facing) -> vec4<f32> {
    let seen = textureLoad(depth_t, vec2<i32>(in.at.xy), 0) * f(10u).w;
    if (abs(seen - floor(max(in.z + 0.002, 0.0))) > 1.5) {
        discard;
    }
    return vec4<f32>(normalize(in.normal + vec3<f32>(0.0, -1e-4, 0.0)) * 0.5 + 0.5, 1.0);
}

// Both at once, where both are wanted: everybody is gone through once less.
struct FacingMoved {
    @builtin(position) at: vec4<f32>,
    @location(0) @interpolate(linear) normal: vec3<f32>,
    @location(1) @interpolate(linear) z: f32,
    @location(2) @interpolate(linear) by: vec2<f32>,
    @location(3) @interpolate(flat) known: u32,
}
struct Both {
    @location(0) facing: vec4<f32>,
    @location(1) moved: vec4<f32>,
}

@vertex
fn vs_both(@builtin(vertex_index) i: u32) -> FacingMoved {
    let m = moved_corner(i);
    var n = vec3<f32>(0.0);
    if (i >= SKIN_BASE) {
        n = unpack4x8snorm(normals[(i - SKIN_BASE) & SKIN_NUMBER]).xyz;
    }
    return FacingMoved(m.at, n, m.z, m.by, m.known);
}

@fragment
fn fs_both(in: FacingMoved) -> Both {
    return Both(facing_pixel(Facing(in.at, in.normal, in.z)), moved_pixel(Moved(in.at, in.by, in.z, in.known)));
}

@fragment
fn fs_weapon_both(in: FacingMoved) -> Both {
    return Both(weapon_pixel(Facing(in.at, in.normal, in.z)), moved_pixel(Moved(in.at, in.by, in.z, in.known)));
}

// Weapons come from packets, which do not say which way they face: that is worked out from their triangles. Flat
// facets, as blades have them. (alpha: two thirds, a person 1)
@vertex
fn vs_weapon(@builtin(vertex_index) i: u32) -> Facing {
    var out: Facing;
    let v = batch.v[0].x + (data[batch.v[0].y + i / 3u] + i % 3u) * 8u;
    let at = (vec2<f32>(bitcast<f32>(data[v]), bitcast<f32>(data[v + 1u])) - f(35u).xy) * f(9u).x + 0.5;
    out.at = vec4<f32>(at.x / f32(batch.v[0].w) * 2.0 - 1.0, 1.0 - at.y / f32(batch.v[1].x) * 2.0, 0.5, 1.0);
    out.normal = vec3<f32>(0.0);
    out.z = f32(data[v + 2u]);
    return out;
}

@fragment
fn fs_weapon(in: Facing) -> @location(0) vec4<f32> {
    return weapon_pixel(in);
}

fn weapon_pixel(in: Facing) -> vec4<f32> {
    let place = world_at(in.at.xy - 0.5, f(10u).y / (in.z + 0.5 - f(10u).x));
    var n = cross(dpdy(place), dpdx(place));
    let seen = textureLoad(depth_t, vec2<i32>(in.at.xy), 0) * f(10u).w;
    if (abs(seen - floor(max(in.z + 0.002, 0.0))) > 1.5) {
        discard;
    }
    n = n / max(length(n), 1e-9);
    if (dot(n, place - f(11u).xyz) > 0.0) {
        n = -n;
    }
    return vec4<f32>(n * 0.5 + 0.5, 2.0 / 3.0);
}

// --- what something on a person is made of, by its colour with the scene's own light taken out

fn colour_of(c: vec3<f32>) -> vec3<f32> {
    return c / max(f(40u).xyz, vec3<f32>(0.15));
}
// 0 to 1: skin's hue, between orange and pink, neither grey nor strong.
fn skin_in(c0: vec3<f32>) -> f32 {
    let c = colour_of(c0);
    let top = max(c.r, max(c.g, c.b));
    let low = min(c.r, min(c.g, c.b));
    let much = (top - low) / max(top, 1e-3);
    let hue = (c.g - c.b) / max(c.r - c.b, 1e-3);  // 0 red, 1 yellow
    return step(c.g, c.r) * step(c.b, c.g) * smoothstep(0.20, 0.30, much) * (1.0 - smoothstep(0.58, 0.70, much)) * smoothstep(0.18, 0.30, hue) * (1.0 - smoothstep(0.62, 0.74, hue)) * smoothstep(0.24, 0.40, top);
}
// Steel is grey, bronze and gold yellow. A blade is likelier to be steel than a sleeve of the same grey.
fn metal_in(c0: vec3<f32>, weapon: bool) -> f32 {
    let c = colour_of(c0);
    let top = max(c.r, max(c.g, c.b));
    let low = min(c.r, min(c.g, c.b));
    let much = (top - low) / max(top, 1e-3);
    let hue = (c.g - c.b) / max(c.r - c.b, 1e-3);
    let gold = step(c.g, c.r) * step(c.b, c.g) * smoothstep(0.62, 0.74, hue) * smoothstep(0.34, 0.46, much) * smoothstep(0.30, 0.45, top);
    if (weapon) {
        return max(1.0 - smoothstep(0.26, 0.48, much), gold) * smoothstep(0.05, 0.14, top);
    }
    let grey = (1.0 - smoothstep(0.12, 0.26, much)) * smoothstep(0.16, 0.30, top) * (1.0 - smoothstep(0.80, 1.0, top));
    return max(grey * 0.42, gold * 0.85);  // (a grey sleeve and a grey plate look the same from here: only a hint)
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

// 0 to 1, without edges.
fn soft_noise(p: vec2<f32>) -> f32 {
    let i = floor(p);
    let g = p - i;
    let w = g * g * (3.0 - 2.0 * g);
    let h = vec4<f32>(dot(i, vec2<f32>(127.1, 311.7)), dot(i + vec2<f32>(1.0, 0.0), vec2<f32>(127.1, 311.7)), dot(i + vec2<f32>(0.0, 1.0), vec2<f32>(127.1, 311.7)), dot(i + 1.0, vec2<f32>(127.1, 311.7)));
    let r = fract(sin(h) * 43758.547);
    return mix(mix(r.x, r.y, w.x), mix(r.z, r.w, w.x), w.y);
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
    if (!sky && (f(12u).w > 0.0 || f(34u).x > 0.0 || f(40u).w > 0.0 || f(41u).x > 0.0)) {
        let g = textureLoad(people_t, p, 0);
        let weapon = g.a > 0.4 && g.a < 0.9;
        let person = g.a > 0.4;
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
        if (person) {
            let v = normalize(f(11u).xyz - place);
            let near = 1.0 - smoothstep(1800.0, 4200.0, away);  // (far off a person is a few pixels, and this would glitter)
            let half_way = max(dot(n, normalize(v - f(12u).xyz)), 0.0);
            let slant = 1.0 - clamp(dot(n, v), 0.0, 1.0);
            let skin = select(skin_in(pixel.rgb) * f(40u).w, 0.0, weapon) * near;
            let metal = metal_in(pixel.rgb, weapon) * f(41u).x * near * (1.0 - skin);
            if (much > 0.0) {
                // The game lights a corner of each triangle at a time; this shapes it by the pixel. Cloth and leather
                // have hardly any shine: a little light along their edges from the sky, and a wide soft sheen.
                let shape = (0.5 + 0.5 * (much - 1.0)) * near * (1.0 - skin);
                c = c * mix(1.0, 0.78 + 0.44 * smoothstep(-0.35, 0.95, toward), shape);
                let edge = slant * slant * slant * (0.35 + 0.65 * clamp(0.5 - n.y * 0.5, 0.0, 1.0)) * mix(0.4, 1.0, lit);
                let sheen = select(0.0, pow(half_way, 9.0) * lit * 0.07 * (much - 1.0), toward > 0.0);
                c = c * (1.0 + (edge * (0.14 + 0.08 * much) + sheen) * (f(34u).yzw * 0.6 + 0.4) * near);
            }
            if (skin > 0.0) {
                // Light goes into skin and comes out beside where it went in, the red the farthest. So the way from
                // light to dark is soft and passes through red, and thin parts glow with the light behind them.
                let wrap = vec3<f32>(smoothstep(-0.70, 0.90, toward), smoothstep(-0.42, 0.92, toward), smoothstep(-0.30, 0.94, toward));
                var s = c;
                let reach = f(33u).xy * f(9u).x / w * 1.6;  // (1.6 units of the world, as pixels)
                if (reach.x > 1.0) {
                    var sum = vec3<f32>(0.0);
                    var weight = 0.0;
                    let turn = noise(vec2<f32>(p)) * 6.2831853;
                    for (var i = 0.0; i < 10.0; i = i + 1.0) {
                        let q = p + vec2<i32>(golden(i, 10.0, turn) * reach);
                        let there = textureLoad(t0, clamp(q, vec2<i32>(f(29u).xy), vec2<i32>(f(29u).zw)), 0).rgb;
                        let k = step(0.9, textureLoad(people_t, q, 0).a) * skin_in(there) * max(1.0 - abs(far_at(q) - w) / (w * 0.02), 0.0);
                        sum = sum + there * k;
                        weight = weight + k;
                    }
                    if (weight > 0.5) {
                        s = s * mix(vec3<f32>(1.0), sum / weight / max(pixel.rgb, vec3<f32>(0.02)), vec3<f32>(0.55, 0.32, 0.22));
                    }
                }
                s = s * (0.80 + 0.36 * wrap);
                s = s + s * vec3<f32>(0.34, 0.06, 0.02) * 4.0 * lit * (1.0 - lit) * 0.6;  // (the edge of a shadow)
                let through = pow(max(dot(-v, -f(12u).xyz), 0.0), 3.0) * slant * slant;
                s = s + s * vec3<f32>(1.0, 0.30, 0.14) * through * 0.55;
                s = s + f(34u).yzw * luma(s) * pow(half_way, 14.0) * lit * 0.08;
                c = mix(c, s, skin);
            }
            if (metal > 0.0) {
                // Metal has no colour of its own light: it shows what is around it, the bright sky, the dark ground
                // and the line between them, tinted, and the sun as a small hard light.
                let mirror = reflect(-v, n);
                let up = -mirror.y;
                let open = smoothstep(-0.30, 0.35, up);  // (how much of what it shows is sky)
                let around = mix(0.88, 1.10, open) + 0.16 * exp(-up * up * 40.0);
                let rim = 0.30 * pow(slant, 5.0);
                let tight = select(22.0, 70.0, weapon);
                let glint = select(0.0, pow(half_way, tight) * select(0.40, 0.95, weapon) + pow(half_way, 7.0) * 0.10, toward > 0.0) * lit;
                let own = colour_of(pixel.rgb);
                let tint = mix(vec3<f32>(1.0), own / max(max(own.r, max(own.g, own.b)), 0.05), 0.7);
                let sky_in_it = f(40u).xyz * tint * open * f(41u).w * (0.35 + 0.65 * lit) * select(0.025, 0.08, weapon) * (1.0 - 0.6 * luma(pixel.rgb));
                let m = c * (around + rim) + sky_in_it + f(34u).yzw * tint * glint * (0.10 + luma(pixel.rgb) * 0.9);
                c = mix(c, m, metal);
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
    if (f(42u).w > 0.0) {
        // Sunbeams: shafts that stand in the air along the sun's way, where a gap in leaves or clouds would let it through.
        // (The battle camera looks down and hardly ever has the sky or the sun in the picture, so they cannot start there.)
        let sun = -f(12u).xyz;
        let side = normalize(cross(vec3<f32>(0.0, 0.0, 1.0), sun));
        let over = cross(sun, side);
        let ray = place - f(11u).xyz;
        let far = min(length(ray), 2400.0);
        let step_on = normalize(ray) * far / 18.0;
        let toward_sun = clamp(dot(normalize(ray), sun) * 0.5 + 0.55, 0.0, 1.0);
        var air = 0.0;
        for (var i = 0.0; i < 18.0; i = i + 1.0) {
            let at = f(11u).xyz + step_on * (i + noise(vec2<f32>(p)));
            let q = vec2<f32>(dot(at, side), dot(at, over) * 0.22) / 150.0 + vec2<f32>(f(42u).x * 0.015, 0.0);
            air = air + smoothstep(0.60, 0.80, soft_noise(q));
        }
        let beam = max(air / 18.0 - 0.06, 0.0) * 1.9 * (1.0 - exp(-far / 1300.0)) * (0.35 + 0.95 * toward_sun);
        c = c + (f(34u).yzw * 0.4 + 0.6) * vec3<f32>(1.0, 0.91, 0.72) * beam * f(42u).w * (1.0 - 0.7 * luma(c));
    }
    if (f(28u).w > 0.0) {
        c = vec3<f32>(0.5 * (luma(c) + 0.02) / (luma(pixel.rgb) + 0.02));  // (PS2_FX_SHOW: only what this does)
    }
    textureStore(out16, p, vec4<f32>(c, pixel.a));
}

// --- weather: what falls or floats is there in the world, a drop or flake to a cell of the air, and what it does to
// the ground (t0 the picture, t2 normals). The world's y points down.

fn hash3(p: vec3<f32>) -> vec3<f32> {
    var q = vec3<u32>(vec3<i32>(p) + vec3<i32>(32768));
    q = q * 1664525u + 1013904223u;
    q.x = q.x + q.y * q.z;
    q.y = q.y + q.z * q.x;
    q.z = q.z + q.x * q.y;
    q = q ^ (q >> vec3<u32>(16u));
    q.x = q.x + q.y * q.z;
    q.y = q.y + q.z * q.x;
    q.z = q.z + q.x * q.y;
    return vec3<f32>(q & vec3<u32>(0xFFFFu)) / 65535.0;
}

// Night where the field was made for the day: moonlight, and hardly any colour in what is dark. Whatever comes from
// the picture has to go through this, what a puddle mirrors too, or the day shows in it.
fn by_night(c: vec3<f32>) -> vec3<f32> {
    if (f(39u).w < 1.5) {
        return c;
    }
    let grey = luma(c);
    return mix(vec3<f32>(grey), c, 0.62) * vec3<f32>(0.50, 0.63, 0.92) * (0.80 + 0.35 * smoothstep(0.25, 0.9, grey));
}

// Clouds of noise, 0 to 1. foot: how much of `p` a pixel covers; what is finer than that is left out, or it would
// glitter as the camera moves.
fn cloudy(p: vec2<f32>, foot: f32) -> f32 {
    var sum = 0.0;
    var much = 0.5;
    var at = p;
    for (var i = 0; i < 4; i = i + 1) {
        let c = floor(at);
        let t = fract(at);
        let s = t * t * (3.0 - 2.0 * t);
        let a = hash3(vec3<f32>(c, 7.0)).x;
        let b = hash3(vec3<f32>(c + vec2<f32>(1.0, 0.0), 7.0)).x;
        let d = hash3(vec3<f32>(c + vec2<f32>(0.0, 1.0), 7.0)).x;
        let e = hash3(vec3<f32>(c + vec2<f32>(1.0, 1.0), 7.0)).x;
        let seen = 1.0 - smoothstep(0.18, 0.55, foot * f32(1u << u32(i)));
        sum = sum + much * mix(0.5, mix(mix(a, b, s.x), mix(d, e, s.x), s.y), seen);
        much = much * 0.5;
        at = at * 2.03 + 17.0;
    }
    return sum;
}

// How much of a view's ray `d` from `o` (up to `end`) is covered by what is in the air. cell: a cell's size; come: the
// way the air has come; share: how many cells have something; size: its half width; tail: how long it is, down; what:
// 0 rain, 1 snow, 2 motes and embers. The second number: which one it was, for its colour.
fn in_the_air(o0: vec3<f32>, d: vec3<f32>, end: f32, cell: vec3<f32>, come: vec3<f32>, lean: vec2<f32>, share: f32, size: f32, tail: f32, what: i32, steps: i32, pixel: f32) -> vec2<f32> {
    // A leaning fall is a straight one in air that leans.
    let o1 = o0 - come;
    let o = vec3<f32>(o1.x - o1.y * lean.x, o1.y, o1.z - o1.y * lean.y) / cell;
    let r = vec3<f32>(d.x - d.y * lean.x, d.y, d.z - d.y * lean.y) / cell;
    let way = select(vec3<f32>(-1.0), vec3<f32>(1.0), r >= vec3<f32>(0.0));
    let per = 1.0 / max(abs(r), vec3<f32>(1e-7));
    var c = floor(o);
    var next = (select(o - c, c + 1.0 - o, r >= vec3<f32>(0.0))) * per;
    var cover = 0.0;
    var who = 0.0;
    var t = 0.0;
    for (var i = 0; i < steps; i = i + 1) {
        let leave = min(next.x, min(next.y, next.z));
        let h = hash3(c);
        let h2 = fract(h.x * 91.7 + h.y * 37.3);
        if (h2 < share) {
            var mid = c + 0.2 + 0.6 * h;
            if (what != 0) {
                let a = f(38u).z * (0.7 + h.z) + h.x * 6.28;
                mid = mid + vec3<f32>(sin(a), 0.35 * sin(a * 0.7 + h.y * 6.0), cos(a * 0.83)) * 0.17;
            }
            let to = (mid - o) * cell;
            let ray = r * cell;
            var at = 0.0;
            var apart = 0.0;
            var along = 1.0;
            if (what == 0) {
                at = dot(to.xz, ray.xz) / max(dot(ray.xz, ray.xz), 1e-6);
                apart = length(to.xz - ray.xz * at);
                let y = (ray.y * at - to.y) / tail;  // -0.5 above, 0.5 below
                along = smoothstep(-0.5, 0.2, y) * (1.0 - smoothstep(0.42, 0.5, y));
            } else {
                at = dot(to, ray) / max(dot(ray, ray), 1e-6);
                apart = length(to - ray * at);
            }
            if (at > 25.0 && at < end) {
                let wide = max(size * (0.6 + 0.8 * h.y), 1e-3);
                let foot = pixel * at;
                let edge = 1.0 - smoothstep(wide * select(0.25, 0.75, what == 0), wide + foot, apart);
                let k = edge * along * min(wide / max(foot * 0.7, 1e-4), 1.0) * smoothstep(45.0, 170.0, at);
                if (k > 0.0) {
                    who = select(who, h.z, k > cover);
                    cover = cover + (1.0 - cover) * k * select(0.85, 0.46, what == 0);
                }
            }
        }
        t = leave;
        if (t > end || cover > 0.95) {
            break;
        }
        let side = vec3<f32>(f32(next.x <= next.y && next.x <= next.z), f32(next.y < next.x && next.y <= next.z), f32(next.z < next.x && next.z < next.y));
        c = c + side * way;
        next = next + side * per;
    }
    return vec2<f32>(cover, who);
}

// Rings where drops fall into water: how the surface leans, a unit's worth of cells at a time.
fn rings(at: vec2<f32>, cell: f32) -> vec3<f32> {
    let q = at / cell;
    let c = floor(q);
    let h = hash3(vec3<f32>(c, 3.0));
    let turn = f(38u).z * (1.3 + h.z * 0.9) + h.x * 7.0;
    let k = hash3(vec3<f32>(c, 11.0 + floor(turn) % 512.0));
    let life = fract(turn);
    let to = q - c - 0.3 - 0.4 * k.xy;
    let r = length(to);
    let ring = (1.0 - smoothstep(0.0, 0.055, abs(r - life * 0.30))) * (1.0 - life) * (1.0 - life);
    let drop = (1.0 - smoothstep(0.02, 0.05, r)) * (1.0 - smoothstep(0.0, 0.16, life));
    return vec3<f32>(to / max(r, 1e-3) * ring, drop + ring * 0.35);
}

// How level the ground is at a pixel, 0 to 1. Over some width of ground, not from pixel to pixel: far away the depth's
// steps are bigger than a pixel is, and a slope from one to the next is another one in every frame.
fn level_at(p: vec2<i32>, place: vec3<f32>, across: f32, along: f32) -> f32 {
    let side = clamp(i32(14.0 / across), 3, 24);
    let deep = clamp(i32(30.0 / along), 3, 24);
    var sum = vec3<f32>(0.0);
    let w = far_at(p);
    // What one step of the depth is there, in the world. Ground goes on for many of them from one place to the next;
    // a far wall's height is less than one, and says nothing.
    let grain = 0.5 * w * w / (f(10u).y * f(10u).z);
    for (var i = 0; i < 4; i = i + 1) {
        let sx = select(-side, side, (i & 1) == 1);
        let sy = select(-deep, deep, (i & 2) == 2);
        let a = p + vec2<i32>(sx, 0);
        let b = p + vec2<i32>(0, sy);
        let wa = far_at(a);
        let wb = far_at(b);
        let va = world_at(vec2<f32>(a), wa) - place;
        let vb = world_at(vec2<f32>(b), wb) - place;
        var n = cross(va, vb);
        n = n * select(1.0, -1.0, n.y > 0.0);
        // (not across an edge: what is much nearer or farther is something else)
        let same = step(abs(wa - w), w * 0.06) * step(abs(wb - w), w * 0.16) * smoothstep(3.0, 8.0, length(vb) / max(grain, 1e-4)) * smoothstep(1.0, 3.0, abs(wb - w) / f(10u).z / max(grain, 1e-4));
        sum = sum + n / max(length(n), 1e-6) * same;
    }
    let size = length(sum);
    if (size < 0.05) {
        return 0.0;
    }
    // (one side that can be trusted is enough: beside a person the other is him)
    return smoothstep(0.62, 0.90, -sum.y / size) * smoothstep(0.05, 0.6, size);
}

@compute @workgroup_size(8, 8)
fn weather(@builtin(global_invocation_id) id: vec3<u32>) {
    if (!inside(id.xy, textureDimensions(out16))) {
        return;
    }
    let p = vec2<i32>(id.xy);
    let first = textureLoad(t0, p, 0);
    var c = first.rgb;
    let w = far_at(p);
    let eye = f(11u).xyz;
    let sky = is_sky(w);
    let place = world_at(vec2<f32>(p), w);
    let ray = place - eye;
    let far = select(length(ray), 60000.0, sky);
    let d = normalize(ray);
    let rain = f(38u).x;
    let snow = f(38u).y;
    let time = f(38u).z;
    let strong = f(38u).w;
    let air = by_night(f(27u).rgb);
    let bright = by_night(f(40u).xyz * f(41u).w);  // (how light it is altogether)
    let g = textureLoad(people_t, p, 0);
    let person = g.a > 0.4;
    let steps = i32(select(26.0, 44.0, strong > 1.0));
    let pixel = f(10u).z / (f(33u).x * f(9u).x);

    c = by_night(c);
    if (sky && f(39u).w > 1.5) {
        c = c * 0.55;
    }
    if (!sky && (rain > 0.0 || snow > 0.0)) {
        let across = pixel * far;                                   // a pixel, in the world
        let along = across / clamp(abs(d.y), 0.04, 1.0);            // and as it lies on the ground, away from us
        let flat_ground = select(level_at(p, place, across, along), 0.0, person);
        let near = 1.0 - smoothstep(1500.0, 4200.0, far);
        if (rain > 0.0 && flat_ground > 0.0) {
            // Wet ground is darker and its colours deeper; in its hollows water stands, and shows the sky and whoever is there.
            let soak = flat_ground * min(rain * 1.6, 1.0);
            let hollow = smoothstep(0.50, 0.62, cloudy(place.xz / 260.0, along / 260.0)) * soak * near;
            let grey = luma(c);
            c = mix(c, max(mix(vec3<f32>(grey), c, 1.18) * 0.80, vec3<f32>(0.0)), soak);
            var lean = vec3<f32>(0.0);
            if (far < 1700.0) {
                lean = rings(place.xz, 34.0) + rings(place.xz + 13.0, 23.0);
                lean = lean * (1.0 - smoothstep(900.0, 1700.0, far)) * min(rain * 1.5, 1.0);
            }
            let top = normalize(vec3<f32>(lean.x * 0.35, -1.0, lean.y * 0.35));
            let bounce = reflect(d, top);
            let fresnel = 0.05 + 0.95 * pow(1.0 - clamp(-dot(d, top), 0.0, 1.0), 4.0);
            var shown = mix(air, vec3<f32>(luma(air)) * 1.05, 0.4) * 0.85;
            if (strong > 1.0 && hollow > 0.02) {
                // Along the mirrored way over the picture, until something stands in it.
                var t = 12.0 + 10.0 * noise(vec2<f32>(p));
                for (var i = 0; i < 18; i = i + 1) {
                    let q = place + bounce * t;
                    let s = q.x * f(4u) + q.y * f(5u) + q.z * f(6u) + f(7u);
                    if (s.w < 1.0) {
                        break;
                    }
                    let at = (s.xy / s.w - f(9u).yz) * f(9u).x;
                    if (at.x < f(29u).x || at.y < f(29u).y || at.x > f(29u).z || at.y > f(29u).w) {
                        break;
                    }
                    let there = far_at(vec2<i32>(at));
                    let behind = (s.w - there) / f(10u).z;
                    if (behind > 0.0 && behind < 14.0 + t * 0.35) {
                        shown = by_night(textureSampleLevel(t0, smooth_s, (at + 0.5) * f(8u).zw, 0.0).rgb);
                        break;
                    }
                    t = t * 1.24;
                }
            }
            c = mix(c, shown, clamp(fresnel * (0.10 * soak + 0.80 * hollow), 0.0, 0.85));
            c = c + (air * 0.5 + 0.12) * lean.z * soak * 0.42 * near;
        }
        if (snow > 0.0) {
            // It lies where it can: on the ground in drifts, and thin on shoulders and helmets.
            let white = vec3<f32>(0.88, 0.93, 1.0) * mix(0.50, 1.0, smoothstep(0.10, 0.50, luma(air))) * clamp(bright * 0.70 + luma(c) * 0.55, vec3<f32>(0.0), vec3<f32>(1.0));
            let drift = cloudy(place.xz / 190.0, along / 190.0) * 0.7 + cloudy(place.xz / 23.0, along / 23.0) * 0.3;
            let lies = flat_ground * smoothstep(0.62 - 0.42 * snow, 0.80 - 0.30 * snow, drift) * (0.35 + 0.40 * snow);
            var on = 0.0;
            if (g.a > 0.9) {
                on = smoothstep(0.55, 0.95, 1.0 - 2.0 * g.y) * 0.45 * min(snow * 1.5, 1.0) * near;
            }
            c = mix(c, white, clamp(max(lies, on), 0.0, 0.9));
        }
    }
    let wind = f(41u).yz;
    if (rain > 0.0) {
        // Far off the single drops run together into a veil.
        let veil = (1.0 - exp(-min(far, 6000.0) * 0.00011 * rain)) * 0.8;
        c = mix(c, air * 0.9 + 0.05, veil);
        let near_by = in_the_air(eye, d, far, vec3<f32>(34.0, 330.0, 34.0), vec3<f32>(0.0, time * 2300.0, 0.0), wind * 0.16, 0.30 + 0.60 * rain, 0.26, 62.0, 0, steps + 12, pixel);
        c = mix(c, min(air * 0.7 + bright * 0.35 + 0.10, vec3<f32>(1.0)), near_by.x * 0.85);
    }
    if (snow > 0.0) {
        let veil = (1.0 - exp(-min(far, 6000.0) * 0.00009 * snow)) * 0.8;
        c = mix(c, air * 0.9 + 0.08, veil);
        let flakes = in_the_air(eye, d, far, vec3<f32>(52.0), vec3<f32>(wind.x * time * 60.0, time * 105.0, wind.y * time * 60.0), vec2<f32>(0.0), 0.12 + 0.60 * snow, 1.25, 0.0, 1, steps, pixel);
        c = mix(c, min(vec3<f32>(0.90, 0.94, 1.0) * (bright * 0.75 + 0.30), vec3<f32>(1.0)), flakes.x);
    }
    if (f(39u).x > 0.0) {
        // Sparks that a fire sends up, each with a beat of its own.
        let e = in_the_air(eye, d, far, vec3<f32>(85.0), vec3<f32>(wind.x * time * 45.0, time * -75.0, wind.y * time * 45.0), vec2<f32>(0.0), f(39u).x * 0.55, 0.62, 0.0, 2, steps, pixel);
        c = c + vec3<f32>(1.0, 0.42, 0.10) * e.x * 1.5 * (0.6 + 0.4 * sin(time * 9.0 + e.y * 40.0));
    }
    if (f(39u).z > 0.0) {
        // Dust in the light, or pollen.
        let m = in_the_air(eye, d, min(far, 1500.0), vec3<f32>(70.0), vec3<f32>(wind.x * time * 26.0, time * 7.0, wind.y * time * 26.0), vec2<f32>(0.0), f(39u).z * 0.16, 0.36, 0.0, 2, steps, pixel);
        c = c + f(34u).yzw * bright * m.x * 0.30;
    }
    if (f(39u).y > 0.0 && !sky) {
        // Fog drifts in banks over the ground.
        let bank = cloudy(place.xz / 900.0 + vec2<f32>(wind * time * 0.035), 0.0) * 1.5 - 0.35;
        let low = exp(-max(f(31u).y - place.y + 40.0, 0.0) / 190.0);
        let thick = clamp(bank, 0.0, 1.0) * low * (1.0 - exp(-max(far - 260.0, 0.0) * 0.0009)) * f(39u).y;
        c = mix(c, air * 0.88 + 0.08, clamp(thick, 0.0, 0.75));
    }
    textureStore(out16, p, vec4<f32>(c, first.a));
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
