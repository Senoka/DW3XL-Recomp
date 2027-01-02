cmake_minimum_required(VERSION 3.20)
project(ps2-web-recomp CXX)

set(CMAKE_CXX_STANDARD 20)
if(MINGW)  # (its headers show the functions of Windows 10 only when asked)
    add_compile_definitions(_WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A00000C)
    add_link_options(-static)
    enable_language(RC)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(PS2_GENERATED "" CACHE PATH "Folder with the C++ generated for a game")

# Which code runs hot, noted down while playing big battles (dw3xl/note_hot_code.py): the compiler puts it together and
# inlines there. 700 people: 96 -> 110 frames a second. PS2_PROFILE_NOTE=ON builds the program that takes the notes.
set(PS2_PROFILE_DATA "" CACHE FILEPATH "notes to build with (.profdata)")
option(PS2_PROFILE_NOTE "take notes" OFF)
if(PS2_PROFILE_NOTE)
    add_compile_options(-fprofile-generate)
    add_link_options(-fprofile-generate)
elseif(PS2_PROFILE_DATA AND EXISTS "${PS2_PROFILE_DATA}")
    add_compile_options("-fprofile-use=${PS2_PROFILE_DATA}" -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin)
endif()

if(EMSCRIPTEN)
    add_compile_options(-msimd128 -mtail-call -fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0 -pthread)
    add_link_options(-msimd128 -mtail-call -fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0 -pthread)
endif()

if(NOT EMSCRIPTEN)
    add_executable(eerecomp
        recomp/main.cpp
        recomp/r5900.cpp
        recomp/elf.cpp
        recomp/analysis.cpp
        recomp/codegen.cpp
        recomp/snr2.cpp)
    target_compile_options(eerecomp PRIVATE -Wall -Wextra)

    add_executable(vujit_dump recomp/vujit_dump.cpp runtime/src/vu_jit.cpp)
    target_include_directories(vujit_dump PRIVATE runtime/include runtime/src)
    add_executable(vurecomp recomp/vurecomp.cpp)
    target_include_directories(vurecomp PRIVATE runtime/include)
    target_compile_options(vurecomp PRIVATE -Wall -Wextra)
    add_executable(ioprecomp recomp/ioprecomp.cpp)
    target_include_directories(ioprecomp PRIVATE runtime/include)
    target_compile_options(ioprecomp PRIVATE -Wall -Wextra)
endif()

add_library(ps2runtime STATIC
    runtime/src/memory.cpp
    runtime/src/dispatch.cpp
    runtime/src/system.cpp
    runtime/src/settings.cpp
    runtime/src/dw3_testbot.cpp
    runtime/src/dw3_parallel.cpp
    runtime/src/dw3_drawlist.cpp
    runtime/src/dw3_land.cpp
    runtime/src/dw3_unlock.cpp
    runtime/src/dw3_effects.cpp
    runtime/src/dw3_localmap.cpp
    runtime/src/dw3_sound.cpp
    runtime/src/dw3_crowd.cpp
    runtime/src/dw3_skips.cpp
    runtime/src/dw3_menu.cpp
    runtime/src/dw3_menu_art.cpp
    runtime/src/dw3_buttons.cpp
    runtime/src/dw3_camera.cpp
    runtime/src/dw3_controls.cpp
    runtime/src/dw3_bars.cpp
    runtime/src/dw3_squads.cpp
    runtime/src/dw3_target.cpp
    runtime/src/vu_units.cpp
    runtime/src/soldier_mesh.cpp
    runtime/src/thread_class.cpp
    runtime/src/dw3_native_vu.cpp
    runtime/src/diagnostics.cpp
    runtime/src/kernel.cpp
    runtime/src/hw.cpp
    runtime/src/cop.cpp
    runtime/src/disc.cpp
    runtime/src/image.cpp
    runtime/src/chd/codecs.cpp
    runtime/src/chd/flac.cpp
    runtime/src/chd/inflate.cpp
    runtime/src/chd/zstd.cpp
    runtime/src/dmac.cpp
    runtime/src/vif.cpp
    runtime/src/vu_micro.cpp
    runtime/src/vu_jit.cpp
    runtime/src/vu_jit_web.cpp
    runtime/src/ipu/ipu.cpp
    runtime/src/gs/gs.cpp
    runtime/src/gs/gif.cpp
    runtime/src/gs/queue.cpp
    runtime/src/gs/raster.cpp
    runtime/src/iop/cpu.cpp
    runtime/src/iop/kernel.cpp
    runtime/src/iop/libs.cpp
    runtime/src/iop/hw.cpp
    runtime/src/iop/spu2.cpp
    runtime/src/iop/sio2.cpp
    runtime/src/iop/io.cpp
    runtime/src/iop/cdvd.cpp
    runtime/src/iop/sif.cpp
    runtime/src/iop/cdvdfsv.cpp)
target_include_directories(ps2runtime PUBLIC runtime/include)
target_compile_options(ps2runtime PRIVATE -Wall -Wextra)

set(PS2_WGPU_DIR "${CMAKE_SOURCE_DIR}/third_party/wgpu-native" CACHE PATH "wgpu-native release folder")
if(EMSCRIPTEN OR EXISTS "${PS2_WGPU_DIR}/lib/libwgpu_native.a" OR (WIN32 AND (EXISTS "${PS2_WGPU_DIR}/lib/wgpu_native.lib" OR EXISTS "${PS2_WGPU_DIR}/lib/wgpu_native.dll.lib")))
    set(PS2_GS_WGSL "${CMAKE_BINARY_DIR}/gs_wgsl.cpp")
    add_custom_command(OUTPUT "${PS2_GS_WGSL}"
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/runtime/src/gs/gpu/gs.wgsl -DOUT=${PS2_GS_WGSL} -DNAME=kGsShader -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
        DEPENDS runtime/src/gs/gpu/gs.wgsl cmake/embed.cmake)
    set(PS2_BLIT_WGSL "${CMAKE_BINARY_DIR}/blit_wgsl.cpp")
    add_custom_command(OUTPUT "${PS2_BLIT_WGSL}"
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/runtime/src/gs/gpu/blit.wgsl -DOUT=${PS2_BLIT_WGSL} -DNAME=kBlitShader -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
        DEPENDS runtime/src/gs/gpu/blit.wgsl cmake/embed.cmake)
    set(PS2_SKIN_WGSL "${CMAKE_BINARY_DIR}/skin_wgsl.cpp")
    add_custom_command(OUTPUT "${PS2_SKIN_WGSL}"
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/runtime/src/gs/gpu/skin.wgsl -DOUT=${PS2_SKIN_WGSL} -DNAME=kSkinShader -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
        DEPENDS runtime/src/gs/gpu/skin.wgsl cmake/embed.cmake)
    set(PS2_FX_WGSL "${CMAKE_BINARY_DIR}/fx_wgsl.cpp")
    add_custom_command(OUTPUT "${PS2_FX_WGSL}"
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/runtime/src/gs/gpu/fx.wgsl -DOUT=${PS2_FX_WGSL} -DNAME=kFxShader -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
        DEPENDS runtime/src/gs/gpu/fx.wgsl cmake/embed.cmake)
    set(PS2_FSR_WGSL "${CMAKE_BINARY_DIR}/fsr_wgsl.cpp")
    add_custom_command(OUTPUT "${PS2_FSR_WGSL}"
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/runtime/src/gs/gpu/fsr.wgsl -DOUT=${PS2_FSR_WGSL} -DNAME=kFsrShader -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
        DEPENDS runtime/src/gs/gpu/fsr.wgsl cmake/embed.cmake)
    set(PS2_HW_WGSL "${CMAKE_BINARY_DIR}/hw_wgsl.cpp")
    add_custom_command(OUTPUT "${PS2_HW_WGSL}"
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/runtime/src/gs/gpu/hw.wgsl -DOUT=${PS2_HW_WGSL} -DNAME=kHwShader -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
        DEPENDS runtime/src/gs/gpu/hw.wgsl cmake/embed.cmake)
    set(PS2_NATIVE_WGSL "${CMAKE_BINARY_DIR}/native_wgsl.cpp")
    add_custom_command(OUTPUT "${PS2_NATIVE_WGSL}"
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/runtime/src/gs/gpu/native.wgsl -DOUT=${PS2_NATIVE_WGSL} -DNAME=kNativeShader -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
        DEPENDS runtime/src/gs/gpu/native.wgsl cmake/embed.cmake)
    target_sources(ps2runtime PRIVATE runtime/src/gs/gpu/gpu.cpp "${PS2_GS_WGSL}" "${PS2_BLIT_WGSL}" "${PS2_HW_WGSL}" "${PS2_NATIVE_WGSL}" "${PS2_SKIN_WGSL}" "${PS2_FX_WGSL}" "${PS2_FSR_WGSL}")
    target_compile_definitions(ps2runtime PUBLIC PS2_GPU)
    if(EMSCRIPTEN)
        target_compile_options(ps2runtime PUBLIC --use-port=emdawnwebgpu)
        target_link_options(ps2runtime PUBLIC --use-port=emdawnwebgpu)
    else()
        target_include_directories(ps2runtime PRIVATE "${PS2_WGPU_DIR}/include")
        if(WIN32)
            option(PS2_WGPU_SHARED "Link wgpu-native as a DLL on Windows" ON)
            if(PS2_WGPU_SHARED)
                target_link_libraries(ps2runtime PUBLIC "${PS2_WGPU_DIR}/lib/wgpu_native.dll.lib")
            else()
                # Static wgpu-native and the Windows libraries it needs.
                target_link_libraries(ps2runtime PUBLIC "${PS2_WGPU_DIR}/lib/wgpu_native.lib"
                    d3d12 d3d11 d3dcompiler dxgi dxguid opengl32 user32 gdi32 ws2_32 userenv bcrypt ntdll advapi32 ole32 oleaut32 propsys runtimeobject shell32)
            endif()
        else()
            target_link_libraries(ps2runtime PUBLIC "${PS2_WGPU_DIR}/lib/libwgpu_native.a" dl pthread m)
        endif()
        if(APPLE)
            target_link_libraries(ps2runtime PUBLIC "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework CoreFoundation" "-framework IOKit" "-framework IOSurface" objc)
        endif()
    endif()
endif()

option(PS2_BUILD_TESTS "Build native synthetic runtime tests (no game data required)" OFF)
if(PS2_BUILD_TESTS AND NOT EMSCRIPTEN)
    enable_testing()
    foreach(name IN ITEMS sif_scratchpad kernel_exit_delete_thread gt3_initialization gt3_state)
        add_executable(${name}_test tests/${name}_test.cpp)
        target_include_directories(${name}_test PRIVATE runtime/src)
        target_link_libraries(${name}_test PRIVATE ps2runtime)
        add_test(NAME ${name} COMMAND ${name}_test)
    endforeach()
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME gt3_core COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/gt3_core_test.py")
    endif()
endif()

if(PS2_GENERATED)
    file(GLOB PS2_UNITS CONFIGURE_DEPENDS "${PS2_GENERATED}/*.cpp")
    add_library(ps2game STATIC ${PS2_UNITS})
    target_include_directories(ps2game PRIVATE "${PS2_GENERATED}")
    target_link_libraries(ps2game PUBLIC ps2runtime)
    target_compile_options(ps2game PRIVATE -Wno-unused-label -Wno-unused-variable)

    if(EMSCRIPTEN)
        set(PS2_WEB_ELF "" CACHE FILEPATH "Game executable preloaded as /game/core.elf")
        set(PS2_WEB_BOOT_FILE "" CACHE FILEPATH "Text file holding the argv[0] the game sees, preloaded as /game/boot.txt")
        set(PS2_WEB_PATCHES "" CACHE FILEPATH "Patch list the runtime writes into memory, preloaded as /game/patches.txt")
        add_executable(ps2web host/web.cpp)
        if(PS2_WEB_BOOT_FILE)
            target_link_options(ps2web PRIVATE "SHELL:--preload-file \"${PS2_WEB_BOOT_FILE}@/game/boot.txt\"")
        endif()
        if(PS2_WEB_PATCHES)
            target_link_options(ps2web PRIVATE "SHELL:--preload-file \"${PS2_WEB_PATCHES}@/game/patches.txt\"")
        endif()
        target_link_libraries(ps2web PRIVATE ps2game ps2runtime)
        target_link_options(ps2web PRIVATE --profiling-funcs -sJSPI -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=268435456 -sPTHREAD_POOL_SIZE=2 -sALLOW_TABLE_GROWTH=1 -lidbfs.js -sSTACK_SIZE=16777216 -sENVIRONMENT=web
            -sEXPORTED_FUNCTIONS=_main,_ps2web_pad,_ps2web_pad_connected,_ps2web_resize,_ps2web_gpu_ms,_ps2web_frames,_ps2web_primitives,_ps2web_audio_ring,_ps2web_audio_queued_ms,_ps2web_idle_ms,_ps2web_vu_interpreted,_ps2web_quick_state,_ps2web_video_options,_ps2web_stream
            -sEXPORTED_RUNTIME_METHODS=callMain,addRunDependency,removeRunDependency,HEAPU8,ENV
            --shell-file ${CMAKE_SOURCE_DIR}/web/shell.html --preload-file ${PS2_WEB_ELF}@/game/core.elf)
        set_target_properties(ps2web PROPERTIES SUFFIX ".html" LINK_DEPENDS ${CMAKE_SOURCE_DIR}/web/shell.html)
        return()
    endif()

    add_executable(ps2run host/main.cpp host/watchdog.cpp)
    target_link_libraries(ps2run PRIVATE ps2game ps2runtime)
    if(MINGW)
        target_link_libraries(ps2run PRIVATE dbghelp winmm dwmapi synchronization)
        target_sources(ps2run PRIVATE host/ps2run.rc)
    endif()
    if(MSVC OR (WIN32 AND NOT MINGW))
        # Link map next to the exe: resolves ps2run+0x... offsets in crash/freeze reports and dumps.
        target_link_options(ps2run PRIVATE "LINKER:/MAP:$<TARGET_FILE_DIR:ps2run>/ps2run.map")
        # Paths in any language (UTF-8 as the process's code page).
        target_link_options(ps2run PRIVATE "LINKER:/MANIFEST:EMBED,/MANIFESTINPUT:${CMAKE_SOURCE_DIR}/host/ps2run.manifest")
    endif()
    if(WIN32 AND PS2_WGPU_SHARED AND EXISTS "${PS2_WGPU_DIR}/lib/wgpu_native.dll")
        set(PS2_WGPU_DLL "${PS2_WGPU_DIR}/lib/wgpu_native.dll")
        if(EXISTS "${CMAKE_SOURCE_DIR}/../wgpu/wgpu_native.dll")   # (the same with small memory blocks: dlss/memory-blocks.patch)
            set(PS2_WGPU_DLL "${CMAKE_SOURCE_DIR}/../wgpu/wgpu_native.dll")
        endif()
        add_custom_command(TARGET ps2run POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PS2_WGPU_DLL}" $<TARGET_FILE_DIR:ps2run>)
        if(EXISTS "${PS2_WGPU_DIR}/lib/libunwind.dll")   # (a wgpu_native.dll made with llvm-mingw needs it)
            add_custom_command(TARGET ps2run POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PS2_WGPU_DIR}/lib/libunwind.dll" $<TARGET_FILE_DIR:ps2run>)
        endif()
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        target_sources(ps2run PRIVATE host/profile.cpp)
        target_compile_definitions(ps2run PRIVATE PS2_PROFILE)
    endif()
    find_package(SDL2 QUIET)
    if(SDL2_FOUND AND NOT EMSCRIPTEN)
        target_sources(ps2run PRIVATE host/window.cpp host/settings_page.cpp)
        target_compile_definitions(ps2run PRIVATE PS2_WINDOW)
        target_link_libraries(ps2run PRIVATE SDL2::SDL2)
        if(WIN32)
            target_link_libraries(ps2run PRIVATE psapi)
            add_custom_command(TARGET ps2run POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL2::SDL2> $<TARGET_FILE_DIR:ps2run>)
        endif()
    endif()
endif()
