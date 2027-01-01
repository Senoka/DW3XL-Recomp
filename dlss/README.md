# dw3_dlss.dll

NVIDIA DLSS behind one small C interface (`dlss.h`). The game loads it by hand (`ps2-web-recomp/runtime/src/gs/gpu/dlss.inl`) and goes on
without it when it is not there. It is compiled apart from the engine because NVIDIA's library needs Microsoft's compiler (`build.cmd`).

In `tools/upscaler`, not in this repository: `dw3_dlss.dll`; `nvngx_dlss.dll` of the [NVIDIA DLSS SDK](https://github.com/NVIDIA/DLSS) 310.6.0;
`dxcompiler.dll` and `dxil.dll` of Microsoft's [DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler).

`native-access.rs` is added at the end of `src/lib.rs` of [wgpu-native](https://github.com/gfx-rs/wgpu-native) v29.0.1.1: three functions that
give the Direct3D 12 objects behind the library's own. Without them the game runs as ever, without DLSS.

`memory-blocks.patch` is for the same library (`src/conv.rs`, and `wgpu-hal` 29.0.3 under it): the card's memory in small blocks instead of
128 and 256 MB ones. The library made that way is `wgpu/wgpu_native.dll`, not in this repository; the build takes it when it is there.
Without it the game runs as ever, with 200 to 280 MB more graphics memory.
