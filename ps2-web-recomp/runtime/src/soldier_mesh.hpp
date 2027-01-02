#pragma once
// A soldier's skinned strips as data for the graphics card (gs/gpu/skin.wgsl), instead of as packets
// made on the processor by VU1 program 7967 (dw3_native_vu.cpp, which has the program in full).
//
// The program takes a strip's vertices, each hung on one to three bones, and for each adds up the
// weighted positions through the bones' matrices and the weighted normals through their lighting
// matrices, then lights, projects and writes texture coordinates, colour and place. What it reads is
// either the same every time (the strip, a part of the model: a Mesh) or the same for a whole person
// (matrices and a few registers: a Pose). So a mesh goes to the graphics card once and a pose once a
// person and frame, 1 to 4 KB, where the vertices were 50 KB and more.
#include <cstdint>
#include <vector>

namespace ps2 {
struct Vu0Regs;
}
namespace ps2::vu::units {
struct Block;
}

namespace ps2::soldier {

inline constexpr std::uint32_t kVertexWords = 4;     // S, T, flags (below), its first influence's place in the mesh
inline constexpr std::uint32_t kInfluenceWords = 8;  // normal x y z, the bone's row; position x y z, weight
// Flags: bits 0-15 the vertex's own part of the no-draw/fog word, 16-17 influences - 1, 18 first of its
// strip, 19 a triangle can end here; on the card also 20-25: how many do so before it, in its 64 (gpu.cpp place_mesh).
inline constexpr std::uint32_t kPoseHeader = 8;      // quadwords ahead of the matrices in a pose
inline constexpr std::uint32_t kLightRows = 16, kPlaceRows = 228, kMostRows = 212;  // where the matrices are in VU1 memory

struct Mesh {
    // Strips in a row that set the same registers to the same values.
    struct Look {
        std::uint32_t first_strip = 0, strips = 0, first_vertex = 0, vertices = 0, triangles = 0;
        std::uint32_t prim = 0, reg_count = 0, regs[4] = {};
        std::uint64_t values[4] = {};
        std::uint32_t first_bone = 0, bones = 0;
        // The drawing thread's: where the settings of this look already are in the batch it was last drawn in, so that the next
        // person who wears it needs none of the registers again (gs/gpu/gpu.cpp draw_look).
        struct Seen {
            std::uint32_t others = 0;                           // the memory the textures come from
            std::uint64_t batch = ~0ull, base = 0, order = 0;   // the batch; what the look does not set itself; native.inl NatNow::key
            std::uint32_t row = 0, state = 0, kind = 0;
            bool people = false;
        };
        mutable Seen seen;
    };
    struct Bone {  // everything of a look that hangs on one bone: a box in the bone's space, its middle and half its sides
        std::uint32_t row;
        float x, y, z, hx, hy, hz;
    };
    std::vector<std::uint32_t> vertices, influences;
    std::vector<std::uint32_t> strip_first;  // each strip's first vertex, and the end
    std::vector<Look> looks;
    std::vector<Bone> bones;
    std::uint32_t rows = 0;                  // the matrices' rows it uses, from the first
    // The drawing thread's: where it lies in the graphics card's mesh memory, if `placed` is the current one.
    mutable std::uint32_t placed = 0, at = 0;
    mutable std::vector<std::uint32_t> ends;  // how many triangles end before each vertex, and all of them
};

struct Pose {
    std::uint32_t rows = 0, words = 0;       // kPoseHeader quadwords, light rows, place rows
    std::uint32_t *data = nullptr;
    // The drawing thread's: in which batch it is already, and where.
    std::uint64_t batch = 0;
    std::uint32_t slot = 0;
};

// The mesh of a block all of whose strips go through program 7967; null when anything about it is
// not as described above. The same content gives the same mesh; meshes are never freed.
const Mesh *mesh_of(const vu::units::Block &block, const std::uint8_t *data);

// Whether VU1's registers are as the program finds them for soldiers.
bool pose_fits(const Vu0Regs &r);
std::uint32_t pose_words(std::uint32_t rows);
void take_pose(Pose &p, const Vu0Regs &r, const std::uint8_t *image);
bool same_registers(const Pose &p, const Vu0Regs &r);

// A box all of a look's vertices are inside, in 1/16 pixels before XYOFFSET (min x, min y, max x,
// max y); a person across the camera's plane gives one without end.
void look_box(const Mesh &m, const Mesh::Look &l, const Pose &p, int box[4]);

// The packet the program would send for a strip, near enough (plain floats): for a state the graphics
// card's path does not take, and to check it. Returns its quadwords; room for 4 + 3 x 75.
std::uint32_t strip_packet(const Mesh &m, const Mesh::Look &l, std::uint32_t strip, const Pose &p, std::uint8_t *out);

}
