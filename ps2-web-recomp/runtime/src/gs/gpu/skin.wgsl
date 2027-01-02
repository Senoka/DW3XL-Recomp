// The soldiers' vertices worked out on the graphics card (gpu.cpp "Hardware batches"): what VU1 program
// 7967 does for a strip (dw3_native_vu.cpp), from the strip's mesh and the person's pose
// (soldier_mesh.hpp has both layouts). Out come vertices as hw.wgsl draws them, one after another, with
// two more things in the last word: the setup row (bits 8-30) and whether a triangle ends here (31).
// Checked against the program's own packets with the same formulas on the processor
// (PS2_HW_SKIN_CHECK=1): of 221 million vertices 99.7% in the same 1/16 pixel, the rest in the next.

struct Params {
    v: array<vec4<u32>, 16>,
}

@group(0) @binding(0) var<uniform> params: Params;
@group(0) @binding(1) var<storage, read> data: array<u32>;
@group(0) @binding(2) var<storage, read> mesh: array<u32>;
@group(0) @binding(3) var<storage, read_write> skinned: array<u32>;
@group(0) @binding(4) var<storage, read_write> normals: array<u32>;
// Three numbers of vertices for each triangle, one triangle after the other: what the card draws people by. It works a vertex out
// once for the three triangles of a strip it is in, and gets nothing for the third of all vertices on which no triangle ends.
@group(0) @binding(5) var<storage, read_write> corners: array<u32>;
@group(0) @binding(6) var<storage, read_write> on_screen: array<u32>;   // three a vertex: where it is on the screen, and its z. The effects go through
// everybody again with that, three times for the shadows alone: out of skinned, eight words each, it was 200 MB a picture in a crowd.

// Parameters: 0 where the items are in data, 1 how many, 2 where the batch's vertices are (a pose is
// among them, at a vertex's place), 3 XYOFFSET's x, 4 its y (1/16 pixels), 5 whether the effects want
// to know which way each vertex faces (fx.wgsl), and for that 8-23 the screen to world matrix; 7 what a z of 1.0 stands for.
fn prm(i: u32) -> u32 {
    return params.v[i / 4u][i % 4u];
}

// An item, up to 64 vertices: where they are in mesh, where they go in skinned, the setup row and how many (less one), the pose, and
// where their triangles go in corners.
const ITEM_WORDS: u32 = 5u;
const SKIN_BASE: u32 = 805306368u;  // (as in hw.wgsl and fx.wgsl)
const SKIN_NEAR: u32 = 939524096u;  // a triangle with a z that does not fit the buffer (hw.wgsl corner)

var<workgroup> wg_z: array<u32, 64>;
const VERTEX_WORDS: u32 = 8u;
const HEADER_WORDS: u32 = 32u;

fn pose_quad(at: u32) -> vec4<f32> {
    return vec4<f32>(bitcast<f32>(data[at]), bitcast<f32>(data[at + 1u]), bitcast<f32>(data[at + 2u]), bitcast<f32>(data[at + 3u]));
}

fn mesh_quad(at: u32) -> vec4<f32> {
    return vec4<f32>(bitcast<f32>(mesh[at]), bitcast<f32>(mesh[at + 1u]), bitcast<f32>(mesh[at + 2u]), bitcast<f32>(mesh[at + 3u]));
}

// m: the vertex's record. The sum of its places through its bones.
fn place(m: u32, matrices: u32) -> vec4<f32> {
    let n = ((mesh[m + 2u] >> 16u) & 3u) + 1u;
    var sum = vec4<f32>(0.0);
    for (var k = 0u; k < n; k = k + 1u) {
        let i = mesh[m + 3u] + k * 8u;
        let r = matrices + mesh[i + 3u] * 4u;
        let p = mesh_quad(i + 4u);
        sum = sum + pose_quad(r) * p.x + pose_quad(r + 4u) * p.y + pose_quad(r + 8u) * p.z + pose_quad(r + 12u) * p.w;
    }
    return sum;
}

fn normal(m: u32, matrices: u32) -> vec3<f32> {
    let n = ((mesh[m + 2u] >> 16u) & 3u) + 1u;
    var sum = vec3<f32>(0.0);
    for (var k = 0u; k < n; k = k + 1u) {
        let i = mesh[m + 3u] + k * 8u;
        let r = matrices + mesh[i + 3u] * 4u;
        let v = mesh_quad(i);
        sum = sum + pose_quad(r).xyz * v.x + pose_quad(r + 4u).xyz * v.y + pose_quad(r + 8u).xyz * v.z;
    }
    return sum;
}

// Which way the vertex faces in the world: its bones take it to the screen's space, and from there back.
fn facing(m: u32, matrices: u32) -> vec3<f32> {
    let n = ((mesh[m + 2u] >> 16u) & 3u) + 1u;
    var d = vec4<f32>(0.0);
    for (var k = 0u; k < n; k = k + 1u) {
        let i = mesh[m + 3u] + k * 8u;
        let r = matrices + mesh[i + 3u] * 4u;
        let v = mesh_quad(i);
        d = d + pose_quad(r) * v.x + pose_quad(r + 4u) * v.y + pose_quad(r + 8u) * v.z;
    }
    let w = d.x * bitcast<vec4<f32>>(params.v[2]) + d.y * bitcast<vec4<f32>>(params.v[3]) + d.z * bitcast<vec4<f32>>(params.v[4]) + d.w * bitcast<vec4<f32>>(params.v[5]);
    return w.xyz / max(length(w.xyz), 1e-6);
}

fn divided(p: vec4<f32>) -> vec3<i32> {
    // A graphics card's division may be off in the last places; one step of Newton's method puts it right.
    let guess = 1.0 / p.w;
    let q = fma(guess, fma(-p.w, guess, 1.0), guess);
    return vec3<i32>(p.xyz * q * 16.0);
}

fn depth_of(at: vec3<i32>) -> u32 {
    return (u32(at.z) >> 4u) & 0xFFFFFFu;
}

// The program's clip test: too deep, or out of the guard band.
fn outside(p: vec4<f32>, guard: vec4<f32>, deepest: f32) -> bool {
    let shift = guard.z * p.w;
    let limit = abs(guard.w * p.w);
    return p.z > abs(deepest) || abs(p.x - shift) > limit || abs(p.y - shift) > limit;
}

@compute @workgroup_size(64)
fn skin(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_index) k: u32) {
    let index = wid.x + wid.y * 1024u;
    if (index >= prm(1u)) {
        return;
    }
    let item = prm(0u) + index * ITEM_WORDS;
    let row = data[item + 2u];
    let here = k <= (row >> 24u);
    var ends = false;
    if (here) {
        ends = work_out(item, row, k);
    }
    workgroupBarrier();
    let m = data[item] + k * 4u;
    let flags = mesh[m + 2u];
    if (!here || (flags & 0x80000u) == 0u) {
        return;
    }
    // The triangle that ends here. One that is held back is a triangle of one point, which is nothing.
    let places = prm(2u) + data[item + 3u] * VERTEX_WORDS;
    let matrices = places + HEADER_WORDS + data[places + 28u] * 4u;
    var highest = wg_z[k];
    for (var back = 1u; back < 3u; back = back + 1u) {
        if (k >= back) {
            highest = max(highest, wg_z[k - back]);
        } else {
            highest = max(highest, depth_of(divided(place(m - back * 4u, matrices))));  // (it is in the item before)
        }
    }
    let base = select(SKIN_BASE, SKIN_NEAR, highest + 8u > prm(7u)) + data[item + 1u] + k;
    let c0 = (data[item + 4u] + ((flags >> 20u) & 63u)) * 3u;
    corners[c0] = select(base, base - 2u, ends);
    corners[c0 + 1u] = select(base, base - 1u, ends);
    corners[c0 + 2u] = base;
}

// One vertex. Whether a triangle ends on it.
fn work_out(item: u32, row: u32, k: u32) -> bool {
    let m = data[item] + k * 4u;
    let pose = prm(2u) + data[item + 3u] * VERTEX_WORDS;
    let lights = pose + HEADER_WORDS;
    let places = lights + data[pose + 28u] * 4u;
    let flags = mesh[m + 2u];

    let p = place(m, places);
    let guard = pose_quad(pose + 16u);
    let deepest = bitcast<f32>(data[pose + 25u]);
    // A vertex out of range takes the triangle that ends on it and the one that ends on the next.
    var held = outside(p, guard, deepest);
    if (!held && (flags & 0x40000u) == 0u) {
        held = outside(place(m - 4u, places), guard, deepest);
    }
    let own = data[pose + 27u];
    let word = (select(flags & 0xFFFFu, own >> 16u, held) + (own & 0xFFFFu)) & 0xFFFFu;

    let l = max(normal(m, lights), vec3<f32>(0.0));
    let c = min(pose_quad(pose).xyz * l.x + pose_quad(pose + 4u).xyz * l.y + pose_quad(pose + 8u).xyz * l.z + pose_quad(pose + 12u).xyz, pose_quad(pose + 20u).xyz);
    let rgb = vec3<u32>(vec3<i32>(c)) & vec3<u32>(0xFFu);

    let at = divided(p);
    let out = data[item + 1u] * VERTEX_WORDS + k * VERTEX_WORDS;
    skinned[out] = bitcast<u32>(f32((at.x & 0xFFFF) - i32(prm(3u))) * 0.0625);
    skinned[out + 1u] = bitcast<u32>(f32((at.y & 0xFFFF) - i32(prm(4u))) * 0.0625);
    wg_z[k] = depth_of(at);
    skinned[out + 2u] = select(wg_z[k], u32(at.z) & 0xFFFFFFFu, prm(6u) != 0u);  // (6: the native way keeps the four bits below as well)
    skinned[out + 3u] = rgb.x | (rgb.y << 8u) | (rgb.z << 16u) | ((data[pose + 26u] & 0xFFu) << 24u);
    if (prm(5u) != 0u) {
        normals[data[item + 1u] + k] = pack4x8snorm(vec4<f32>(facing(m, places), 0.0));
        let own_number = data[item + 1u] + k;
        on_screen[own_number * 3u] = skinned[out];
        on_screen[own_number * 3u + 1u] = skinned[out + 1u];
        on_screen[own_number * 3u + 2u] = wg_z[k];
    }
    skinned[out + 4u] = mesh[m];
    skinned[out + 5u] = mesh[m + 1u];
    skinned[out + 6u] = data[pose + 24u];
    let ends = (flags & 0x80000u) != 0u && (word & 0x8000u) == 0u;
    skinned[out + 7u] = ((word >> 4u) & 0xFFu) | ((row & 0x7FFFFFu) << 8u) | select(0u, 0x80000000u, ends);
    return ends;
}
