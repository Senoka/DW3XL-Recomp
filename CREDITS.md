# Credits

- **Samir Nuri (snuri00)**: [ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp), the recompiler and the runtime (MIT), with changes
  for Windows and for this game.
- **exoteric33**: [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp), the `.chd` decoders (MIT, notice in
  `ps2-web-recomp/runtime/src/chd/NOTICE`).
- **Michael** of the Musou Warriors Discord, and the authors credited in it: the Dynasty Warriors 3 XL patch collection.
- **jpd002**: the film decoder's tables come from [Play!](https://github.com/jpd002/Play-) (BSD 2-clause, notice in
  `ps2-web-recomp/runtime/src/ipu/NOTICE`).
- **NVIDIA DLSS**: DLSS Super Resolution (the 4.5 model) comes from the [NVIDIA DLSS SDK](https://github.com/NVIDIA/DLSS) 310.6.0.
  © NVIDIA Corporation. NVIDIA, NVIDIA GeForce RTX™, NVIDIA RTX™ and DLSS are trademarks of NVIDIA Corporation.
- **AMD**: FidelityFX Super Resolution 1.0 and 2.2 (MIT, notice in `ps2-web-recomp/runtime/src/gs/gpu/FSR2-NOTICE`).
- **Claude** (Anthropic) and **Codex** (OpenAI) wrote much of the code and the patches, directed and tested by the project's owner.

In the download, each under its own licence: [SDL2](https://www.libsdl.org), [wgpu-native](https://github.com/gfx-rs/wgpu-native) (with three
functions added, `dlss/native-access.rs`, and smaller memory blocks, `dlss/memory-blocks.patch`), Microsoft's [DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler) and
parts of [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) with [LLVM](https://llvm.org) and [mingw-w64](https://www.mingw-w64.org).

The setup window takes its pictures and letters from the player's own disc. None of them are in this repository or the download.

Dynasty Warriors 3 and Xtreme Legends were made by Omega Force and published by Koei.
