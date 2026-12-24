/* dw3_dlss.dll: NVIDIA DLSS behind a small C interface, for the game's Direct3D 12 pictures.
   The game loads it by hand: without the file, or on a card or system without it, it simply goes on. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { DLSS_BRIDGE_VERSION = 1 };
enum { DLSS_SR = 2 };

/* One picture. The resources are ID3D12Resource*, not in use by an open command list; `color`, `depth` and `motion` are in the
   state UNORDERED_ACCESS and `out` in PIXEL | NON_PIXEL_SHADER_RESOURCE, and are left so. */
typedef struct DlssPicture {
    void *color, *depth, *motion, *out;
    uint32_t width, height, out_width, out_height;
    float jitter_x, jitter_y; /* the makers' sign: how far the picture is moved against its pixels' middles, in small pixels */
    float near_plane, fov_y;  /* depth = near_plane / distance (1 near, 0 endless); radians */
    float frame_ms;
    int32_t reset; /* another scene: forget the pictures before */
} DlssPicture;

/* `device`, `queue`: ID3D12Device*, ID3D12CommandQueue*. `folder`: where the makers' files are; `data`: a folder for DLSS's notes.
   Answers bits: 1 << kind that can be used. */
typedef uint32_t (*DlssBridgeInit)(uint32_t version, void *device, void *queue, const wchar_t *folder, const wchar_t *data);
typedef const char *(*DlssBridgeText)(int32_t kind);                        /* what it is, or why it cannot be used */
typedef int32_t (*DlssBridgeRun)(int32_t kind, const DlssPicture *picture); /* 1: done (the work is on the queue); 0: not */
typedef void (*DlssBridgeRest)(void);                                       /* waits for the chip and gives the memory back */

#ifdef __cplusplus
}
#endif
