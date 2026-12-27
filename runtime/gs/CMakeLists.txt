# gsr: the GS renderer (drakan::gs). The GS emulation (gsr_core) drives one of two backends, chosen at run time
# (gsr::Config::api, drakan.ini [video] renderer): the shared WebGPU backend (every platform, the default) or Direct3D 11
# (Windows only; DLSS and DXR ray tracing). Library variants: gsr (D3D11 only), gsr_webgpu (WebGPU only), gsr_both.
#   drakan::gs_headers   public headers only (gsr/*.h incl. the object-motion job metadata); every platform
#   drakan::gs           the renderer: gsr_both on Windows (WebGPU and D3D11), gsr_webgpu on Linux and in the browser
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR) # standalone configure
    cmake_minimum_required(VERSION 3.21)
    project(drakan_gs LANGUAGES CXX)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/DrakanComponents.cmake")
drakan_component_begin(gs)

# Object-motion job metadata is standard C++, also used by generated/runtime headers and non-Windows executors.
add_library(drakan_gs_headers INTERFACE)
add_library(drakan::gs_headers ALIAS drakan_gs_headers)
target_include_directories(drakan_gs_headers INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")

# Texture hashes, PNG/DDS pack decoding and upscaling are shared across renderers.
# Keep them available even when the Direct3D renderer cannot be built.
find_package(Threads REQUIRED)
add_library(drakan_texture STATIC src/gs_texup.cpp src/gs_texup.h src/menu_pictures.cpp src/menu_pictures.h src/menu_picture_list.h src/texture_pack.cpp include/gsr/texture_pack.h)
add_library(drakan::texture ALIAS drakan_texture)
target_link_libraries(drakan_texture PUBLIC drakan::gs_headers PRIVATE drakan::options Threads::Threads)

# Compiled shader blob cache (memory + disk, one compile per key); portable, the D3D11 compiler wrapper uses it.
add_library(gsr_shader_cache STATIC src/shader_cache.cpp src/shader_cache.h)
target_include_directories(gsr_shader_cache PUBLIC src)
target_link_libraries(gsr_shader_cache PUBLIC Threads::Threads PRIVATE drakan::options)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/PortableGpu.cmake")

if(EMSCRIPTEN)
  target_link_options(drakan_texture INTERFACE "-sFETCH=1")
endif()

if(DRAKAN_BUILD_RUNTIME_TESTS)
  if(TARGET drakan::portable_gpu)
    add_executable(gsr_test_portable_gpu tests/test_portable_gpu.cpp)
    target_link_libraries(gsr_test_portable_gpu PRIVATE drakan::portable_gpu)
    if(EMSCRIPTEN)
      target_compile_options(drakan_portable_gpu PRIVATE -pthread -fwasm-exceptions)
      target_compile_options(gsr_test_portable_gpu PRIVATE -pthread -fwasm-exceptions)
      target_link_options(gsr_test_portable_gpu PRIVATE -pthread -fwasm-exceptions
        "-sPROXY_TO_PTHREAD=1" "-sPTHREAD_POOL_SIZE=1" "-sEXIT_RUNTIME=1" "-sALLOW_BLOCKING_ON_MAIN_THREAD=0")
      add_custom_command(TARGET gsr_test_portable_gpu POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/tests/portable_gpu.html"
          "$<TARGET_FILE_DIR:gsr_test_portable_gpu>/portable_gpu.html"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DRAKAN_ROOT_DIR}/runtime/web/portable_gpu_worker.js"
          "$<TARGET_FILE_DIR:gsr_test_portable_gpu>/portable_gpu_worker.js" VERBATIM)
    else()
      add_test(NAME portable_gpu COMMAND gsr_test_portable_gpu)
      set_tests_properties(portable_gpu PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    endif()
  endif()
  add_executable(gsr_test_shader_cache tests/test_shader_cache.cpp)
  target_link_libraries(gsr_test_shader_cache PRIVATE gsr_shader_cache)
  target_compile_options(gsr_test_shader_cache PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG> $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-UNDEBUG>)
  add_test(NAME shader_cache COMMAND gsr_test_shader_cache)
  add_executable(gsr_test_renderer_choice tests/test_renderer_choice.cpp)
  target_link_libraries(gsr_test_renderer_choice PRIVATE drakan::gs_headers)
  add_test(NAME renderer_choice COMMAND gsr_test_renderer_choice)
  add_executable(gsr_test_vertex_path tests/test_vertex_path.cpp)
  target_link_libraries(gsr_test_vertex_path PRIVATE drakan::gs_headers)
  add_test(NAME vertex_path COMMAND gsr_test_vertex_path)
  add_executable(gsr_test_program_motion tests/test_program_motion.cpp)
  target_include_directories(gsr_test_program_motion PRIVATE src)
  target_link_libraries(gsr_test_program_motion PRIVATE drakan::gs_headers)
  add_test(NAME program_motion COMMAND gsr_test_program_motion)
  # The backend-neutral rules of vertex-program draws (src/vertex_program_draw.h).
  add_executable(gsr_test_vertex_program_draw tests/test_vertex_program_draw.cpp src/motion_history.cpp)
  target_include_directories(gsr_test_vertex_program_draw PRIVATE src)
  target_link_libraries(gsr_test_vertex_program_draw PRIVATE drakan::gs_headers)
  add_test(NAME vertex_program_draw COMMAND gsr_test_vertex_program_draw)
  add_executable(gsr_test_renderer_session tests/test_renderer_session.cpp)
  target_link_libraries(gsr_test_renderer_session PRIVATE drakan::gs_headers)
  add_test(NAME renderer_session COMMAND gsr_test_renderer_session)
  # Which results mean a removed device, its plain-word description and the forced-loss hook (src/device_loss.h).
  add_executable(gsr_test_device_loss tests/test_device_loss.cpp)
  target_include_directories(gsr_test_device_loss PRIVATE src)
  target_link_libraries(gsr_test_device_loss PRIVATE drakan::gs_headers)
  add_test(NAME device_loss_policy COMMAND gsr_test_device_loss)
  # Frame generation decisions (src/framegen_policy.h): generator, pauses, resets, rings, frame numbers.
  add_executable(gsr_test_framegen_policy tests/test_framegen_policy.cpp)
  target_include_directories(gsr_test_framegen_policy PRIVATE src)
  add_test(NAME framegen_policy COMMAND gsr_test_framegen_policy)
  if(WIN32)
    # What the HUD covers of a window image (src/framegen_interface.h), on Windows' software renderer.
    add_executable(gsr_test_framegen_interface tests/test_framegen_interface.cpp)
    target_include_directories(gsr_test_framegen_interface PRIVATE src)
    target_compile_definitions(gsr_test_framegen_interface PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(gsr_test_framegen_interface PRIVATE d3d11 d3dcompiler)
    add_test(NAME framegen_interface COMMAND gsr_test_framegen_interface)
    set_tests_properties(framegen_interface PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
  endif()
  add_executable(gsr_test_texup tests/test_texup.cpp)
  target_link_libraries(gsr_test_texup PRIVATE drakan::texture drakan::options)
  target_include_directories(gsr_test_texup PRIVATE src)
  add_test(NAME texup COMMAND gsr_test_texup)
endif()

# The renderer's GPU interface on WebGPU (rhi.h): every target with a WebGPU implementation.
if(TARGET drakan::gpu)
  add_library(drakan_gs_rhi STATIC src/rhi.h src/rhi_open.h src/rhi_webgpu.cpp src/rhi_proxy.cpp)
  add_library(drakan::gs_rhi ALIAS drakan_gs_rhi)
  target_include_directories(drakan_gs_rhi PUBLIC src)
  target_link_libraries(drakan_gs_rhi PUBLIC drakan::gpu PRIVATE drakan::options)
  if(DRAKAN_BUILD_RUNTIME_TESTS AND NOT EMSCRIPTEN)
    add_executable(gsr_test_rhi tests/test_rhi.cpp)
    target_link_libraries(gsr_test_rhi PRIVATE drakan_gs_rhi drakan::options)
    drakan_stage_webgpu(gsr_test_rhi)
    add_test(NAME rhi COMMAND gsr_test_rhi)
    set_tests_properties(rhi PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    # the draw data of the vertex stage through the texture path a device without vertex storage buffers takes
    add_test(NAME rhi_texture_draw_data COMMAND gsr_test_rhi)
    set_tests_properties(rhi_texture_draw_data PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120
      ENVIRONMENT "GSR_VERTEX_CONSTANTS=texture")
  endif()
endif()

# Vertex stages (gsr/vertex_stage.h): the description, its CPU evaluation and the integer arithmetic library on the
# CPU; the generated WGSL on every graphics API under WebGPU; the generated HLSL on the software adapter as well
# (vertex_program, further down, is the Direct3D 11 hardware run). GPU tests skip (77 / "skipped") without an adapter.
if(DRAKAN_BUILD_RUNTIME_TESTS AND NOT EMSCRIPTEN)
  add_executable(gsr_test_vertex_stage tests/test_vertex_stage.cpp)
  target_include_directories(gsr_test_vertex_stage PRIVATE src include)
  target_link_libraries(gsr_test_vertex_stage PRIVATE Threads::Threads)
  add_test(NAME vertex_stage COMMAND gsr_test_vertex_stage)
  set_tests_properties(vertex_stage PROPERTIES TIMEOUT 300)
  if(TARGET drakan::gpu)
    add_executable(gsr_test_vertex_stage_webgpu tests/test_vertex_stage_webgpu.cpp)
    target_include_directories(gsr_test_vertex_stage_webgpu PRIVATE src include)
    target_link_libraries(gsr_test_vertex_stage_webgpu PRIVATE drakan::gpu)
    drakan_stage_webgpu(gsr_test_vertex_stage_webgpu)
    add_test(NAME vertex_stage_webgpu COMMAND gsr_test_vertex_stage_webgpu)
    add_test(NAME vertex_stage_webgpu_vulkan COMMAND gsr_test_vertex_stage_webgpu)
    set_tests_properties(vertex_stage_webgpu vertex_stage_webgpu_vulkan PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
    set_tests_properties(vertex_stage_webgpu_vulkan PROPERTIES ENVIRONMENT "DRAKAN_GPU_BACKEND=vulkan")
    if(WIN32)
      add_test(NAME vertex_stage_webgpu_d3d12 COMMAND gsr_test_vertex_stage_webgpu)
      set_tests_properties(vertex_stage_webgpu_d3d12 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300
        ENVIRONMENT "DRAKAN_GPU_BACKEND=dx12")
    endif()
    # The WGSL of a vertex-program draw in a vertex stage (src/vertex_program_wgsl_draw.h, the WebGPU backend's path)
    add_executable(gsr_test_vertex_program_webgpu tests/test_vertex_program_webgpu.cpp)
    target_include_directories(gsr_test_vertex_program_webgpu PRIVATE src include)
    target_link_libraries(gsr_test_vertex_program_webgpu PRIVATE drakan::gpu)
    drakan_stage_webgpu(gsr_test_vertex_program_webgpu)
    add_test(NAME vertex_program_webgpu_vulkan COMMAND gsr_test_vertex_program_webgpu)
    set_tests_properties(vertex_program_webgpu_vulkan PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600
      ENVIRONMENT "DRAKAN_GPU_BACKEND=vulkan")
    if(WIN32)
      add_test(NAME vertex_program_webgpu_d3d12 COMMAND gsr_test_vertex_program_webgpu)
      set_tests_properties(vertex_program_webgpu_d3d12 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600
        ENVIRONMENT "DRAKAN_GPU_BACKEND=dx12")
    endif()
  endif()
  if(WIN32)
    add_test(NAME vertex_program_warp COMMAND gsr_test_vertex_program)
    set_tests_properties(vertex_program_warp PROPERTIES TIMEOUT 600 ENVIRONMENT "GSR_VP_WARP=1")
  endif()
endif()

# The batch path as a generated vertex stage (gsr/vertex_batch_stage.h): its CPU evaluation against
# gsr/vertex_batch.h; the generated HLSL (both arithmetic libraries) by stream output on Direct3D 11, hardware and
# software adapter; the generated WGSL on every graphics API under WebGPU. GPU tests skip (77) without an adapter.
if(DRAKAN_BUILD_RUNTIME_TESTS AND NOT EMSCRIPTEN)
  add_executable(gsr_test_vertex_batch_stage tests/test_vertex_batch_stage.cpp)
  target_include_directories(gsr_test_vertex_batch_stage PRIVATE src include)
  add_test(NAME vertex_batch_stage COMMAND gsr_test_vertex_batch_stage)
  set_tests_properties(vertex_batch_stage PROPERTIES TIMEOUT 300)
  if(TARGET drakan::gpu)
    add_executable(gsr_test_vertex_batch_webgpu tests/test_vertex_batch_webgpu.cpp)
    target_include_directories(gsr_test_vertex_batch_webgpu PRIVATE src include)
    target_link_libraries(gsr_test_vertex_batch_webgpu PRIVATE drakan::gpu)
    drakan_stage_webgpu(gsr_test_vertex_batch_webgpu)
    add_test(NAME vertex_batch_webgpu_vulkan COMMAND gsr_test_vertex_batch_webgpu)
    set_tests_properties(vertex_batch_webgpu_vulkan PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300
      ENVIRONMENT "DRAKAN_GPU_BACKEND=vulkan")
    if(WIN32)
      add_test(NAME vertex_batch_webgpu_d3d12 COMMAND gsr_test_vertex_batch_webgpu)
      set_tests_properties(vertex_batch_webgpu_d3d12 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300
        ENVIRONMENT "DRAKAN_GPU_BACKEND=dx12")
    endif()
  endif()
  if(WIN32)
    add_executable(gsr_test_vertex_batch_program tests/test_vertex_batch_program.cpp)
    target_include_directories(gsr_test_vertex_batch_program PRIVATE src include)
    target_compile_definitions(gsr_test_vertex_batch_program PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(gsr_test_vertex_batch_program PRIVATE d3d11 d3dcompiler)
    add_test(NAME vertex_batch_program COMMAND gsr_test_vertex_batch_program)
    add_test(NAME vertex_batch_program_warp COMMAND gsr_test_vertex_batch_program)
    set_tests_properties(vertex_batch_program vertex_batch_program_warp PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    set_tests_properties(vertex_batch_program_warp PROPERTIES ENVIRONMENT "GSR_VP_WARP=1")
  endif()
endif()

# The GS emulation shared by both backends.
add_library(gsr_core STATIC
  src/gs_core.cpp
  src/image_io.cpp
  src/runtime_flags.cpp src/runtime_flags.h
  src/thread_name.cpp src/thread_name.h
  src/latency.cpp include/gsr/latency.h src/framegen_policy.h
  src/motion_history.cpp src/motion_history.h
  src/guide_camera.cpp src/guide_camera.h
  src/ray_scene.cpp src/ray_scene.h src/ray_bvh.cpp src/ray_bvh.h src/ray_normals.h src/surface_geometry.h src/surface_builder.h src/resident_scene.h
  src/gs_internal.h src/backend_select.inl
  include/gsr/gsr.h include/gsr/movie_frames.h)
target_include_directories(gsr_core PUBLIC src)
target_link_libraries(gsr_core PUBLIC drakan::gs_headers drakan::texture PRIVATE drakan::options)
if(WIN32)
  target_compile_definitions(gsr_core PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# The WebGPU backend (docs/proposals/webgpu-renderer.md): every target with a WebGPU implementation.
if(TARGET drakan::gs_rhi)
  add_library(gsr_webgpu_backend STATIC
    src/wgpu_backend.cpp src/wgpu_backend_impl.h src/gs_backend_shared.h src/gs_texture_cache.inl src/gs_draw.inl src/gs_targets.inl src/gs_backend_api.inl src/gs_present.inl src/gs_images.inl src/gs_pipeline_state.h src/wgpu_device.cpp src/wgpu_targets.cpp src/wgpu_textures.cpp
    src/wgpu_draw.cpp src/wgpu_present.cpp src/wgpu_capture.cpp src/wgpu_images.cpp
    src/wgpu_temporal.cpp src/wgpu_ray.cpp src/wgpu_ray.h src/ray_trace.wgsl src/gs_shaders_wgsl.h
    src/wgpu_vertex_program.cpp src/vertex_program_wgsl_draw.h)
  # ray_trace.wgsl as a byte array (MSVC limits string literals to 16 KB); reconfigured when the shader changes.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ray_trace.wgsl")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/ray_trace.wgsl" GSR_RAY_WGSL HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," GSR_RAY_WGSL "${GSR_RAY_WGSL}")
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ray_trace_wgsl.cpp"
    CONTENT "namespace gsr {\nextern const char kRayTraceWgsl[];\nconst char kRayTraceWgsl[] = {${GSR_RAY_WGSL}0};\n}\n")
  target_sources(gsr_webgpu_backend PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ray_trace_wgsl.cpp")
  target_include_directories(gsr_webgpu_backend PRIVATE src)
  target_link_libraries(gsr_webgpu_backend PUBLIC gsr_core PRIVATE drakan::gs_rhi drakan::texture drakan::options)
  if(WIN32)
    target_compile_definitions(gsr_webgpu_backend PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  endif()
  add_library(gsr_webgpu STATIC src/backend_select_webgpu.cpp)
  target_link_libraries(gsr_webgpu PUBLIC gsr_core gsr_webgpu_backend PRIVATE drakan::options)
  if(NOT WIN32)
    # gsr_core calls gsr::Backend, which gsr_webgpu defines. Declaring the cycle makes CMake repeat these static
    # libraries, so single-pass linkers (GNU ld) see gsr_webgpu again after gsr_core. Windows also has the D3D11
    # variants, so gsr_core cannot name one there (and MSVC rescans libraries anyway).
    target_link_libraries(gsr_core INTERFACE gsr_webgpu)
    # Two repeats leave the last gsr_webgpu_backend scan without a gsr_core after it, so the motion-history and guide-camera
    # objects that only the backend's later-extracted members need stay unresolved: repeat the cycle more often.
    set_property(TARGET gsr_core gsr_webgpu gsr_webgpu_backend PROPERTY LINK_INTERFACE_MULTIPLICITY 4)
  endif()
  if(DRAKAN_BUILD_RUNTIME_TESTS AND NOT EMSCRIPTEN)
    # The synthetic GIF scenes and their pixel checks, rendered by the WebGPU backend (gsr_test_synthetic runs them
    # on Direct3D 11).
    set(GSR_WEBGPU_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/gs-webgpu")
    add_executable(gsr_test_synthetic_webgpu tests/test_synthetic.cpp)
    target_link_libraries(gsr_test_synthetic_webgpu PRIVATE gsr_webgpu)
    target_compile_definitions(gsr_test_synthetic_webgpu PRIVATE "GSR_OUT_DIR=\"${GSR_WEBGPU_OUT_DIR}\"" GSR_TEST_WEBGPU=1)
    target_include_directories(gsr_test_synthetic_webgpu PRIVATE src)
    drakan_stage_webgpu(gsr_test_synthetic_webgpu)
    add_executable(gsr_test_ray_trace tests/test_ray_trace.cpp)
    target_link_libraries(gsr_test_ray_trace PRIVATE gsr_webgpu drakan::gs_rhi)
    target_include_directories(gsr_test_ray_trace PRIVATE src)
    drakan_stage_webgpu(gsr_test_ray_trace)
    add_test(NAME ray_trace COMMAND gsr_test_ray_trace)
    add_test(NAME ray_trace_water_coverage COMMAND gsr_test_ray_trace --water-coverage-only)
    set_tests_properties(ray_trace ray_trace_water_coverage PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    # The readback-avoidance checks (solid mirror, partial uploads) on the WebGPU backend, as partial_upload on D3D11.
    add_executable(gsr_test_partial_upload_webgpu tests/test_synthetic.cpp)
    target_link_libraries(gsr_test_partial_upload_webgpu PRIVATE gsr_webgpu)
    target_compile_definitions(gsr_test_partial_upload_webgpu PRIVATE GSR_PARTIAL_UPLOAD_ONLY=1 GSR_TEST_WEBGPU=1
      "GSR_OUT_DIR=\"${GSR_WEBGPU_OUT_DIR}\"")
    target_include_directories(gsr_test_partial_upload_webgpu PRIVATE src)
    drakan_stage_webgpu(gsr_test_partial_upload_webgpu)
    add_test(NAME partial_upload_webgpu COMMAND gsr_test_partial_upload_webgpu)
    set_tests_properties(partial_upload_webgpu PROPERTIES TIMEOUT 120)
    add_test(NAME synthetic_webgpu COMMAND gsr_test_synthetic_webgpu)
    set_tests_properties(synthetic_webgpu PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
    # The same suites held to Vulkan (drakan.ini renderer = vulkan); 77 = this machine has no Vulkan adapter.
    add_test(NAME synthetic_webgpu_vulkan COMMAND gsr_test_synthetic_webgpu --gpu-api vulkan
      --out "${GSR_WEBGPU_OUT_DIR}-vulkan")
    set_tests_properties(synthetic_webgpu_vulkan PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
    add_test(NAME ray_trace_vulkan COMMAND gsr_test_ray_trace)
    set_tests_properties(ray_trace_vulkan PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120
      ENVIRONMENT "DRAKAN_GPU_BACKEND=vulkan")
    # The capture replay tool on the WebGPU backend (gsr_replay is the Direct3D 11 one): the same GS stream through
    # both backends, for picture comparisons (--hashes) and timing (--bench).
    add_executable(gsr_replay_webgpu tests/replay.cpp)
    target_link_libraries(gsr_replay_webgpu PRIVATE gsr_webgpu)
    target_compile_definitions(gsr_replay_webgpu PRIVATE "GSR_OUT_DIR=\"${GSR_WEBGPU_OUT_DIR}\"")
    drakan_stage_webgpu(gsr_replay_webgpu)
    # A lost device leaves a renderer that reports it and ignores further work (no abort inside wgpu-native).
    add_test(NAME device_loss_webgpu COMMAND gsr_test_synthetic_webgpu --device-loss-only)
    set_tests_properties(device_loss_webgpu PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    add_test(NAME device_loss_vulkan COMMAND gsr_test_synthetic_webgpu --device-loss-only --gpu-api vulkan)
    set_tests_properties(device_loss_vulkan PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    add_test(NAME rhi_vulkan COMMAND gsr_test_rhi)
    set_tests_properties(rhi_vulkan PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 ENVIRONMENT "DRAKAN_GPU_BACKEND=vulkan")
  endif()
  # The players stage wgpu_native beside the executable.
  set(GSR_WEBGPU_SELECTED ON CACHE INTERNAL "drakan::gs includes the WebGPU backend")
  if(NOT WIN32)
    add_library(drakan::gs ALIAS gsr_webgpu) # Linux and the browser: the only GPU renderer there
  endif()
else()
  set(GSR_WEBGPU_SELECTED OFF CACHE INTERNAL "drakan::gs includes the WebGPU backend")
endif()

if(NOT WIN32)
  return()
endif()
set(CMAKE_CXX_EXTENSIONS OFF)

set(GSR_PS2RECOMP_GS_INCLUDE "${DRAKAN_PS2RECOMP_DIR}/ps2xRuntime/include"
    CACHE PATH "PS2Recomp ps2xRuntime include dir (used only to cross-check swizzle tables in tests)")
set(GSR_BUILD_TESTS ${DRAKAN_BUILD_RUNTIME_TESTS})

# D3DCompile through the blob cache, with the start-up prewarm accounting (src/shader_compile_d3d.h).
add_library(gsr_shader_compile STATIC src/shader_compile_d3d.cpp src/shader_compile_d3d.h)
target_compile_definitions(gsr_shader_compile PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(gsr_shader_compile PUBLIC gsr_shader_cache d3dcompiler PRIVATE drakan::options)

add_library(gsr_d3d11_backend STATIC
  src/d3d11_backend.cpp src/d3d11_backend_impl.h src/d3d11_adapter.h src/gs_backend_shared.h src/gs_texture_cache.inl src/gs_draw.inl src/gs_targets.inl src/gs_backend_api.inl src/gs_present.inl src/gs_images.inl src/gs_pipeline_state.h
  src/d3d11_device.cpp src/d3d11_device_loss.cpp src/d3d11_textures.cpp src/d3d11_targets.cpp src/d3d11_world.cpp src/d3d11_images.cpp src/d3d11_terrain.cpp src/d3d11_material.cpp src/d3d11_vertex_program.cpp src/dlssnr_compose.cpp
  src/d3d11_draw.cpp src/d3d11_present.cpp src/d3d11_capture.cpp
  src/temporal.cpp src/temporal.h src/upscaler_factory.cpp src/upscaler_factory.h
  src/nr_guides.cpp src/nr_guides.h src/sr_combined.cpp src/sr_combined.h
  src/ray_water.cpp src/ray_water.h
  src/d3d11_framegen.cpp src/d3d11_framegen.h src/present12.cpp src/present12.h src/framegen_interface.h src/framegen_generator.h
  src/gs_mem.h src/gs_texdecode.h src/gs_shaders.h)
target_include_directories(gsr_d3d11_backend PRIVATE src)
target_compile_definitions(gsr_d3d11_backend PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(gsr_d3d11_backend PUBLIC gsr_core gsr_shader_compile d3d11 dxgi d3dcompiler PRIVATE d3d12 drakan::texture drakan::options)

# D3D11 only (its tests), and the Windows game's renderer with both backends.
add_library(gsr STATIC src/backend_select_d3d11.cpp)
target_link_libraries(gsr PUBLIC gsr_core gsr_d3d11_backend PRIVATE drakan::options)
if(TARGET gsr_webgpu_backend)
  add_library(gsr_both STATIC src/backend_select_both.cpp)
  target_link_libraries(gsr_both PUBLIC gsr_core gsr_d3d11_backend gsr_webgpu_backend PRIVATE drakan::options)
  add_library(drakan::gs ALIAS gsr_both)
else()
  add_library(drakan::gs ALIAS gsr)
endif()

# Hardware ray tracing (DXR water reflections, ray-traced shadows). Needs the D3D11/D3D12 interop helper
# (src/nr_interop.cpp) and the DirectX Shader Compiler (dxc) from the Windows SDK.
option(GSR_DXR "Build the DXR ray-traced water / shadows when dxc is available" ON)
if(GSR_DXR)
  file(GLOB GSR_DXC_SDK_DIRS "C:/Program Files (x86)/Windows Kits/10/bin/*/x64")
  # Newest SDK first: old SDKs ship a dxc without shader model 6.5.
  list(SORT GSR_DXC_SDK_DIRS COMPARE NATURAL ORDER DESCENDING)
  find_program(GSR_DXC NAMES dxc HINTS "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64" ${GSR_DXC_SDK_DIRS})
  if(GSR_DXC)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ray_water_bytecode.h"
      COMMAND "${GSR_DXC}" -T cs_6_5 -E main -O3 -Ges
        -Fh "${CMAKE_CURRENT_BINARY_DIR}/ray_water_bytecode.h" -Vn g_rayWater
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ray_water.hlsl"
      DEPENDS src/ray_water.hlsl VERBATIM)
    target_sources(gsr_d3d11_backend PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ray_water_bytecode.h")
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ray_cached_compose_bytecode.h"
      COMMAND "${GSR_DXC}" -T cs_6_5 -E main -O3 -Ges -D RAY_CACHE_TRANSPORT=1
        -Fh "${CMAKE_CURRENT_BINARY_DIR}/ray_cached_compose_bytecode.h" -Vn g_rayCachedCompose
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ray_water.hlsl"
      DEPENDS src/ray_water.hlsl VERBATIM)
    target_sources(gsr_d3d11_backend PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ray_cached_compose_bytecode.h")
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ray_dry_compose_bytecode.h"
      COMMAND "${GSR_DXC}" -T cs_6_5 -E main -O3 -Ges -D RAY_CACHE_TRANSPORT=1 -D RAY_DRY_COMPOSE=1
        -Fh "${CMAKE_CURRENT_BINARY_DIR}/ray_dry_compose_bytecode.h" -Vn g_rayDryCompose
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ray_water.hlsl"
      DEPENDS src/ray_water.hlsl VERBATIM)
    target_sources(gsr_d3d11_backend PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ray_dry_compose_bytecode.h")
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ray_sky_bytecode.h"
      COMMAND "${GSR_DXC}" -T cs_6_5 -E skyMain -O3 -Ges
        -Fh "${CMAKE_CURRENT_BINARY_DIR}/ray_sky_bytecode.h" -Vn g_raySky
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ray_water.hlsl"
      DEPENDS src/ray_water.hlsl VERBATIM)
    target_sources(gsr_d3d11_backend PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ray_sky_bytecode.h")
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ray_transport_bytecode.h"
      COMMAND "${GSR_DXC}" -T cs_6_5 -E transportMain -O3 -Ges
        -Fh "${CMAKE_CURRENT_BINARY_DIR}/ray_transport_bytecode.h" -Vn g_rayTransport
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ray_water.hlsl"
      DEPENDS src/ray_water.hlsl VERBATIM)
    target_sources(gsr_d3d11_backend PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ray_transport_bytecode.h")
    target_include_directories(gsr_d3d11_backend PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_sources(gsr_d3d11_backend PRIVATE src/nr_interop.cpp)
    target_compile_definitions(gsr_d3d11_backend PRIVATE GSR_HAVE_DXR_WATER=1)
    target_link_libraries(gsr_d3d11_backend PRIVATE d3d12)
    message(STATUS "gsr: DXR ray tracing ON (dxc: ${GSR_DXC})")
  else()
    message(STATUS "gsr: DXR ray tracing OFF (dxc not found; install the Windows 10/11 SDK)")
  endif()
endif()

# Optional DLSS Super Resolution module (NVIDIA NGX SDK, Windows / NVIDIA only; see docs/reference/dlss.md). Everything outside src/dlss_*.cpp and src/temporal.*
# only sees the gsr::Upscaler interface, so with GSR_DLSS=OFF (or no SDK) the stub is linked and the renderer is unchanged.
set(GSR_DLSS_SDK_DIR "" CACHE PATH "NVIDIA DLSS SDK checkout (github.com/NVIDIA/DLSS); user-supplied, never vendored")
option(GSR_DLSS "Build the DLSS module when the SDK is present (off by default; the drakan-dlss build turns it on)" OFF)
if(GSR_DLSS AND EXISTS "${GSR_DLSS_SDK_DIR}/include/nvsdk_ngx.h" AND EXISTS "${GSR_DLSS_SDK_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib")
  # dlssnr_ngx.cpp: DLSS 5 neural rendering through the same SDK, on Direct3D 12 (off unless the player adds the runtime)
  target_sources(gsr_d3d11_backend PRIVATE src/dlss_ngx.cpp src/dlssnr_ngx.cpp src/nr_interop.cpp)
  target_link_libraries(gsr_d3d11_backend PRIVATE d3d12 dxgi wintrust crypt32 version)
  target_include_directories(gsr_d3d11_backend PRIVATE "${GSR_DLSS_SDK_DIR}/include")
  target_compile_definitions(gsr_d3d11_backend PRIVATE GSR_HAVE_DLSS=1) # nothing outside the backend reads it: PUBLIC rebuilt all of ps2_runtime on every toggle
  target_link_libraries(gsr_d3d11_backend PUBLIC
    optimized "${GSR_DLSS_SDK_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib"
    debug "${GSR_DLSS_SDK_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_d_dbg.lib")
  message(STATUS "gsr: DLSS module ON (${GSR_DLSS_SDK_DIR})")
else()
  target_sources(gsr_d3d11_backend PRIVATE src/dlss_stub.cpp src/dlssnr_stub.cpp)
  message(STATUS "gsr: DLSS module OFF")
endif()

# Optional AMD FSR modules (FidelityFX API on Direct3D 12, any vendor's GPU). The headers come from the user's own SDK
# download (scripts/buildtool/fetch_fsr_sdk.py); AMD's DLLs are loaded at run time and never linked. Files in src/fsr_*
# include the SDK headers relative to GSR_FSR_SDK_DIR ("upscalers/include/ffx_upscale.h").
set(GSR_FSR_SDK_DIR "" CACHE PATH "AMD FSR SDK folder (api/, upscalers/, framegeneration/, signedbin/); user-supplied, never vendored")
option(GSR_FSR "Build the AMD FSR modules when the SDK is present" OFF)
if(GSR_FSR AND EXISTS "${GSR_FSR_SDK_DIR}/api/include/dx12/ffx_api_dx12.h" AND EXISTS "${GSR_FSR_SDK_DIR}/upscalers/include/ffx_upscale.h")
  target_sources(gsr_d3d11_backend PRIVATE src/fsr_runtime.cpp src/fsr_upscaler.cpp src/signed_module.cpp src/nr_interop.cpp)
  # AMD's DLLs throw through their extern "C" functions, which /EHsc takes for impossible: a catch could be dropped.
  if(MSVC)
    set_source_files_properties(src/fsr_runtime.cpp PROPERTIES COMPILE_OPTIONS "/EHs;/EHc-")
  endif()
  target_include_directories(gsr_d3d11_backend SYSTEM PRIVATE "${GSR_FSR_SDK_DIR}")
  target_compile_definitions(gsr_d3d11_backend PRIVATE GSR_HAVE_FSR=1)
  target_link_libraries(gsr_d3d11_backend PRIVATE d3d12 wintrust crypt32)
  set(GSR_HAVE_FSR ON)
  message(STATUS "gsr: FSR module ON (${GSR_FSR_SDK_DIR})")
else()
  target_sources(gsr_d3d11_backend PRIVATE src/fsr_stub.cpp)
  message(STATUS "gsr: FSR module OFF")
endif()

# Frame generation (docs/reference/dlss.md): DLSS Frame Generation through NVIDIA Streamline (headers only; the signed
# libraries are loaded at run time) and FSR Frame Generation through the FSR module above. Each has a stub.
set(GSR_STREAMLINE_SDK_DIR "" CACHE PATH "NVIDIA Streamline SDK folder (include/, bin/x64/); user-supplied, never vendored")
option(GSR_STREAMLINE "Build DLSS Frame Generation when the Streamline SDK is present" OFF)
if(GSR_STREAMLINE AND EXISTS "${GSR_STREAMLINE_SDK_DIR}/include/sl_dlss_g.h")
  target_sources(gsr_d3d11_backend PRIVATE src/framegen_streamline.cpp src/streamline_signature.cpp src/streamline_signature.h)
  set_source_files_properties(src/framegen_streamline.cpp src/streamline_signature.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${GSR_STREAMLINE_SDK_DIR}/include")
  message(STATUS "gsr: DLSS Frame Generation ON (${GSR_STREAMLINE_SDK_DIR})")
else()
  target_sources(gsr_d3d11_backend PRIVATE src/framegen_streamline_stub.cpp)
  message(STATUS "gsr: DLSS Frame Generation OFF")
endif()
if(GSR_HAVE_FSR AND EXISTS "${GSR_FSR_SDK_DIR}/framegeneration/include/ffx_framegeneration.h" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/framegen_fsr.cpp")
  target_sources(gsr_d3d11_backend PRIVATE src/framegen_fsr.cpp)
else()
  target_sources(gsr_d3d11_backend PRIVATE src/framegen_fsr_stub.cpp)
endif()
if(GSR_BUILD_TESTS)
  # A tool, not a ctest: opens a window and records the screen (tests/framegen_scene.cpp).
  add_executable(gsr_framegen_scene tests/framegen_scene.cpp)
  target_include_directories(gsr_framegen_scene PRIVATE src)
  target_compile_definitions(gsr_framegen_scene PRIVATE NOMINMAX)
  target_link_libraries(gsr_framegen_scene PRIVATE gsr_d3d11_backend)
endif()
if(MSVC)
  target_compile_options(gsr_d3d11_backend PRIVATE /MP)
endif()

get_filename_component(GSR_OUT_DIR_DEFAULT "${DRAKAN_ROOT_DIR}/build/gs" ABSOLUTE)
set(GSR_OUT_DIR "${GSR_OUT_DIR_DEFAULT}" CACHE PATH "Default directory for test screenshots")
file(TO_NATIVE_PATH "${GSR_OUT_DIR}" GSR_OUT_DIR_NATIVE)
string(REPLACE "\\" "\\\\" GSR_OUT_DIR_ESC "${GSR_OUT_DIR_NATIVE}")

if(GSR_BUILD_TESTS)
  add_executable(gsr_test_dlssnr_policy tests/test_dlssnr_policy.cpp)
  target_include_directories(gsr_test_dlssnr_policy PRIVATE src)
  target_compile_options(gsr_test_dlssnr_policy PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  add_test(NAME dlssnr_policy COMMAND gsr_test_dlssnr_policy)
  # Which graphics card the renderer starts on (src/d3d11_adapter.h), on this PC's own adapters.
  add_executable(gsr_test_d3d11_adapter tests/test_d3d11_adapter.cpp)
  target_include_directories(gsr_test_d3d11_adapter PRIVATE src)
  target_link_libraries(gsr_test_d3d11_adapter PRIVATE d3d11 dxgi)
  target_compile_definitions(gsr_test_d3d11_adapter PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  add_test(NAME d3d11_adapter COMMAND gsr_test_d3d11_adapter)
  set_tests_properties(d3d11_adapter PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
  add_executable(gsr_test_dlssnr_compose tests/test_dlssnr_compose.cpp)
  target_include_directories(gsr_test_dlssnr_compose PRIVATE src)
  target_link_libraries(gsr_test_dlssnr_compose PRIVATE gsr d3d11)
  target_compile_options(gsr_test_dlssnr_compose PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  target_compile_definitions(gsr_test_dlssnr_compose PRIVATE NOMINMAX)
  add_test(NAME dlssnr_compose COMMAND gsr_test_dlssnr_compose)
  # Needs an NVIDIA GPU and the player's own nvngx_dlssnr.dll (DRAKAN_DLSS_NEURAL_DIR); skips otherwise.
  add_executable(gsr_test_dlssnr tests/test_dlssnr.cpp)
  target_include_directories(gsr_test_dlssnr PRIVATE src)
  target_link_libraries(gsr_test_dlssnr PRIVATE gsr d3d11)
  target_compile_options(gsr_test_dlssnr PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  target_compile_definitions(gsr_test_dlssnr PRIVATE NOMINMAX)
  add_test(NAME dlssnr COMMAND gsr_test_dlssnr)
  set_tests_properties(dlssnr PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  add_executable(gsr_test_model_motion tests/test_model_motion.cpp src/thread_name.cpp)
  target_include_directories(gsr_test_model_motion PRIVATE src include)
  target_compile_options(gsr_test_model_motion PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  add_executable(gsr_test_mem_stamp tests/test_mem_stamp.cpp)
  target_include_directories(gsr_test_mem_stamp PRIVATE src)

  add_executable(gsr_test_image_upload tests/test_image_upload.cpp)
  target_include_directories(gsr_test_image_upload PRIVATE src)
  if(MSVC)
    target_compile_options(gsr_test_image_upload PRIVATE /UNDEBUG)
  endif()
  add_executable(gsr_test_rt_readback tests/test_rt_readback.cpp)
  target_include_directories(gsr_test_rt_readback PRIVATE src)
  target_link_libraries(gsr_test_rt_readback PRIVATE d3d11 d3dcompiler gsr_shader_compile)
  if(MSVC)
    target_compile_options(gsr_test_rt_readback PRIVATE /UNDEBUG)
  endif()
  add_executable(gsr_test_ray_water tests/test_ray_water.cpp)
  add_executable(gsr_test_world_readback tests/test_world_readback.cpp)
  target_include_directories(gsr_test_world_readback PRIVATE src)
  target_link_libraries(gsr_test_world_readback PRIVATE gsr)
  target_compile_options(gsr_test_world_readback PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  add_test(NAME world_readback COMMAND gsr_test_world_readback)
  set_tests_properties(world_readback PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  add_executable(gsr_test_renderer_teardown tests/test_renderer_teardown.cpp)
  target_include_directories(gsr_test_renderer_teardown PRIVATE src)
  target_link_libraries(gsr_test_renderer_teardown PRIVATE gsr)
  target_compile_options(gsr_test_renderer_teardown PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  add_test(NAME renderer_teardown COMMAND gsr_test_renderer_teardown)
  set_tests_properties(renderer_teardown PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  add_executable(gsr_test_warm_draws tests/test_warm_draws.cpp)
  target_include_directories(gsr_test_warm_draws PRIVATE src)
  target_link_libraries(gsr_test_warm_draws PRIVATE gsr)
  target_compile_options(gsr_test_warm_draws PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  add_test(NAME warm_draws COMMAND gsr_test_warm_draws)
  set_tests_properties(warm_draws PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  add_executable(gsr_test_scene_geometry tests/test_scene_geometry.cpp)
  target_include_directories(gsr_test_scene_geometry PRIVATE src "${GSR_PS2RECOMP_GS_INCLUDE}/../src/lib")
  target_link_libraries(gsr_test_scene_geometry PRIVATE gsr)
  target_compile_options(gsr_test_scene_geometry PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  add_test(NAME scene_geometry COMMAND gsr_test_scene_geometry)
  if(GSR_HAVE_FSR)
    add_executable(gsr_test_fsr_runtime tests/test_fsr_runtime.cpp)
    target_include_directories(gsr_test_fsr_runtime PRIVATE src "${GSR_FSR_SDK_DIR}")
    target_link_libraries(gsr_test_fsr_runtime PRIVATE gsr d3d12)
    target_compile_definitions(gsr_test_fsr_runtime PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(gsr_test_fsr_runtime PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
    add_test(NAME fsr_runtime COMMAND gsr_test_fsr_runtime)
    set_tests_properties(fsr_runtime PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120
      ENVIRONMENT "DRAKAN_FSR_DIR=${GSR_FSR_SDK_DIR}/signedbin")
    # Signs of jitter and motion, reset and the copy path on a synthetic picture with a known answer.
    add_executable(gsr_test_fsr_upscaler tests/test_fsr_upscaler.cpp)
    target_include_directories(gsr_test_fsr_upscaler PRIVATE src)
    target_link_libraries(gsr_test_fsr_upscaler PRIVATE gsr d3d11)
    target_compile_definitions(gsr_test_fsr_upscaler PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    add_test(NAME fsr_upscaler COMMAND gsr_test_fsr_upscaler)
    set_tests_properties(fsr_upscaler PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180
      ENVIRONMENT "DRAKAN_FSR_DIR=${GSR_FSR_SDK_DIR}/signedbin")
  endif()
  add_executable(gsr_test_upscaler_choice tests/test_upscaler_choice.cpp)
  target_include_directories(gsr_test_upscaler_choice PRIVATE include)
  target_compile_options(gsr_test_upscaler_choice PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  add_test(NAME upscaler_choice COMMAND gsr_test_upscaler_choice)
  add_executable(gsr_test_surface_builder tests/test_surface_builder.cpp)
  target_include_directories(gsr_test_surface_builder PRIVATE src include)
  target_link_libraries(gsr_test_surface_builder PRIVATE gsr)
  target_compile_options(gsr_test_surface_builder PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  add_test(NAME surface_builder COMMAND gsr_test_surface_builder)
  # The GPU reconstruction of streamed draws against the CPU path, bit for bit (needs a D3D11.1 adapter with doubles).
  add_executable(gsr_test_surface_gpu tests/test_surface_gpu.cpp)
  target_include_directories(gsr_test_surface_gpu PRIVATE src include)
  target_link_libraries(gsr_test_surface_gpu PRIVATE gsr d3d11)
  target_compile_definitions(gsr_test_surface_gpu PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_compile_options(gsr_test_surface_gpu PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>)
  add_test(NAME surface_gpu COMMAND gsr_test_surface_gpu)
  set_tests_properties(surface_gpu PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  target_include_directories(gsr_test_ray_water PRIVATE src)
  target_link_libraries(gsr_test_ray_water PRIVATE gsr d3d12)
  target_compile_definitions(gsr_test_ray_water PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(gsr_test_ray_water PRIVATE /UNDEBUG)
  endif()
  add_executable(gsr_test_temporal_presentation tests/test_temporal_presentation.cpp)
  target_include_directories(gsr_test_temporal_presentation PRIVATE src)
  if(MSVC)
    target_compile_options(gsr_test_temporal_presentation PRIVATE /UNDEBUG)
  endif()
  add_executable(gsr_test_ray_status tests/test_ray_status.cpp)
  target_include_directories(gsr_test_ray_status PRIVATE src)
  target_compile_options(gsr_test_ray_status PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/UNDEBUG,-UNDEBUG>)
  add_executable(gsr_test_ray_pass_loader tests/test_ray_pass_loader.cpp)
  target_include_directories(gsr_test_ray_pass_loader PRIVATE src)
  target_compile_options(gsr_test_ray_pass_loader PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/UNDEBUG,-UNDEBUG>)
  target_link_libraries(gsr_test_ray_pass_loader PRIVATE Threads::Threads)
  add_executable(gsr_test_rt_upload tests/test_rt_upload.cpp)
  target_include_directories(gsr_test_rt_upload PRIVATE src)
  add_executable(gsr_test_rt_texture_source tests/test_rt_texture_source.cpp)
  target_include_directories(gsr_test_rt_texture_source PRIVATE src)
  add_executable(gsr_test_rt_sync_rows tests/test_rt_sync_rows.cpp)
  target_include_directories(gsr_test_rt_sync_rows PRIVATE src)
  add_executable(gsr_test_draw_state_cache tests/test_draw_state_cache.cpp)
  target_include_directories(gsr_test_draw_state_cache PRIVATE src)
  add_executable(gsr_test_packed_strips tests/test_packed_strips.cpp)
  target_include_directories(gsr_test_packed_strips PRIVATE src include)
  add_executable(gsr_test_draw_join tests/test_draw_join.cpp)
  target_include_directories(gsr_test_draw_join PRIVATE src include)
  add_executable(gsr_test_motion_coverage tests/test_motion_coverage.cpp)
  target_include_directories(gsr_test_motion_coverage PRIVATE src)
  add_executable(gsr_test_terrain_detail tests/test_terrain_detail.cpp)
  target_include_directories(gsr_test_terrain_detail PRIVATE src include)
  add_executable(gsr_test_material_detail tests/test_material_detail.cpp)
  target_include_directories(gsr_test_material_detail PRIVATE src include)
  if(WIN32)
    target_link_libraries(gsr_test_material_detail PRIVATE d3dcompiler)
  endif()
  add_executable(gsr_test_ray_water_tiles tests/test_ray_water_tiles.cpp)
  target_include_directories(gsr_test_ray_water_tiles PRIVATE src)
  add_executable(gsr_test_upscale_render_size tests/test_upscale_render_size.cpp)
  target_include_directories(gsr_test_upscale_render_size PRIVATE src)
  add_executable(gsr_test_gpu_pass_stats tests/test_gpu_pass_stats.cpp)
  target_include_directories(gsr_test_gpu_pass_stats PRIVATE src)
  add_executable(gsr_test_work_trail tests/test_work_trail.cpp)
  target_include_directories(gsr_test_work_trail PRIVATE src)
  add_test(NAME work_trail COMMAND gsr_test_work_trail)
  add_executable(gsr_test_motion_segments tests/test_motion_segments.cpp)
  target_include_directories(gsr_test_motion_segments PRIVATE src include)
  add_executable(gsr_test_rt_upload_gpu tests/test_rt_upload_gpu.cpp)
  target_include_directories(gsr_test_rt_upload_gpu PRIVATE src)
  target_compile_definitions(gsr_test_rt_upload_gpu PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(gsr_test_rt_upload_gpu PRIVATE d3d11 d3dcompiler gsr_shader_compile)
  # The vertex-program shader against its CPU evaluation (gsr/vertex_program.h); skips without double support.
  add_executable(gsr_test_vertex_program tests/test_vertex_program.cpp)
  target_include_directories(gsr_test_vertex_program PRIVATE src include)
  target_compile_definitions(gsr_test_vertex_program PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(gsr_test_vertex_program PRIVATE d3d11 d3dcompiler)
  # The motion-vector history value of a vertex-program draw, shader against CPU (stream output).
  add_executable(gsr_test_vertex_program_history tests/test_vertex_program_history.cpp)
  target_include_directories(gsr_test_vertex_program_history PRIVATE src include tests)
  target_compile_definitions(gsr_test_vertex_program_history PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(gsr_test_vertex_program_history PRIVATE d3d11 d3dcompiler dxgi)
  add_executable(gsr_test_sr_sharpness tests/test_sr_sharpness.cpp src/sr_combined.cpp)
  target_include_directories(gsr_test_sr_sharpness PRIVATE src include)
  target_compile_definitions(gsr_test_sr_sharpness PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(gsr_test_sr_sharpness PRIVATE d3d11 d3dcompiler gsr_shader_compile)
  add_executable(gsr_test_alpha_pipeline tests/test_alpha_pipeline.cpp)
  target_include_directories(gsr_test_alpha_pipeline PRIVATE src include)
  target_link_libraries(gsr_test_alpha_pipeline PRIVATE d3dcompiler)
  add_executable(gsr_test_hud_page tests/test_hud_page.cpp)
  add_executable(gsr_test_title_backdrop tests/test_title_backdrop.cpp)
  add_executable(gsr_test_texture_decode tests/test_texture_decode.cpp)
  target_include_directories(gsr_test_texture_decode PRIVATE src include)
  add_executable(gsr_test_palette_hd tests/test_palette_hd.cpp)
  target_include_directories(gsr_test_palette_hd PRIVATE src include)
  add_executable(gsr_test_rt_sampling tests/test_rt_sampling.cpp)
  target_include_directories(gsr_test_rt_sampling PRIVATE src include)
  target_link_libraries(gsr_test_rt_sampling PRIVATE d3dcompiler)
  add_executable(gsr_test_rt_sampling_pixels tests/test_rt_sampling_pixels.cpp)
  target_include_directories(gsr_test_rt_sampling_pixels PRIVATE src)
  target_link_libraries(gsr_test_rt_sampling_pixels PRIVATE d3d11 d3dcompiler dxguid)
  if(MSVC)
    target_compile_options(gsr_test_rt_sampling_pixels PRIVATE /W4 /WX /O2)
  endif()
  add_executable(gsr_test_sprite_footprint tests/test_sprite_footprint.cpp)
  target_include_directories(gsr_test_sprite_footprint PRIVATE src)
  # Assertions are the test oracle even in a Release test build.
  if(MSVC)
    target_compile_options(gsr_test_sprite_footprint PRIVATE /UNDEBUG)
  else()
    target_compile_options(gsr_test_sprite_footprint PRIVATE -UNDEBUG)
  endif()
  add_executable(gsr_test_motion_history tests/test_motion_history.cpp src/motion_history.cpp)
  target_include_directories(gsr_test_motion_history PRIVATE src)
  add_executable(gsr_test_motion_shader tests/test_motion_shader.cpp)
  target_include_directories(gsr_test_motion_shader PRIVATE src)
  target_link_libraries(gsr_test_motion_shader PRIVATE d3d11 d3dcompiler)
  add_executable(gsr_test_stretch_depth tests/test_stretch_depth.cpp)
  target_include_directories(gsr_test_stretch_depth PRIVATE src)
  target_link_libraries(gsr_test_stretch_depth PRIVATE d3d11 d3dcompiler)
  add_executable(gsr_test_nr_guides tests/test_nr_guides.cpp src/nr_guides.cpp src/guide_camera.cpp)
  target_include_directories(gsr_test_nr_guides PRIVATE src)
  target_link_libraries(gsr_test_nr_guides PRIVATE d3d11 d3dcompiler gsr_shader_compile)
  target_compile_definitions(gsr_test_nr_guides PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  add_executable(gsr_test_swizzle tests/test_swizzle.cpp)
  target_include_directories(gsr_test_swizzle PRIVATE src)
  if(EXISTS "${GSR_PS2RECOMP_GS_INCLUDE}/runtime/gs/ps2_gs_psmt8.h")
    target_include_directories(gsr_test_swizzle PRIVATE "${GSR_PS2RECOMP_GS_INCLUDE}")
    target_compile_definitions(gsr_test_swizzle PRIVATE GSR_HAVE_PS2RECOMP_TABLES=1)
  endif()

  add_executable(gsr_test_synthetic tests/test_synthetic.cpp)
  target_link_libraries(gsr_test_synthetic PRIVATE gsr)
  target_compile_definitions(gsr_test_synthetic PRIVATE "GSR_OUT_DIR=\"${GSR_OUT_DIR_ESC}\"")
  target_include_directories(gsr_test_synthetic PRIVATE src)
  # The Direct3D 11 twin of device_loss_webgpu (one source): a removed device found at the end of a frame, in a draw
  # Map and in a texture creation leaves a renderer that reports it and forwards nothing more.
  foreach(site frame map texture)
    add_test(NAME device_loss_d3d11_${site} COMMAND gsr_test_synthetic --device-loss-only --device-loss-site ${site})
    set_tests_properties(device_loss_d3d11_${site} PROPERTIES TIMEOUT 60)
  endforeach()

  add_executable(gsr_test_partial_upload tests/test_synthetic.cpp)
  target_link_libraries(gsr_test_partial_upload PRIVATE gsr)
  target_include_directories(gsr_test_partial_upload PRIVATE src)
  target_compile_definitions(gsr_test_partial_upload PRIVATE GSR_PARTIAL_UPLOAD_ONLY=1 "GSR_OUT_DIR=\"${GSR_OUT_DIR_ESC}\"")
  add_test(NAME partial_upload COMMAND gsr_test_partial_upload)
  set_tests_properties(partial_upload PROPERTIES TIMEOUT 120)

  add_executable(gsr_replay tests/replay.cpp)
  target_link_libraries(gsr_replay PRIVATE gsr)
  target_compile_definitions(gsr_replay PRIVATE "GSR_OUT_DIR=\"${GSR_OUT_DIR_ESC}\"")

  add_executable(texaudit tests/texaudit.cpp)
  target_link_libraries(texaudit PRIVATE gsr)
  target_include_directories(texaudit PRIVATE src)
  target_compile_definitions(texaudit PRIVATE "GSR_OUT_DIR=\"${GSR_OUT_DIR_ESC}\"")

  add_executable(gsr_test_live tests/test_live.cpp)
  target_link_libraries(gsr_test_live PRIVATE gsr psapi)
  get_filename_component(GSR_DEFAULT_CAPTURE_PATH "${DRAKAN_ROOT_DIR}/build/captures/gscap_20261016_194452.bin" ABSOLUTE)
  target_compile_definitions(gsr_test_live PRIVATE "GSR_OUT_DIR=\"${GSR_OUT_DIR_ESC}\"" "GSR_DEFAULT_CAPTURE=\"${GSR_DEFAULT_CAPTURE_PATH}\"")

  add_executable(gsr_test_precise_sleep tests/test_precise_sleep.cpp)
  target_include_directories(gsr_test_precise_sleep PRIVATE "${DRAKAN_PS2RECOMP_DIR}/ps2xRuntime/src/lib")

  add_executable(gsr_test_scene_models tests/test_scene_models.cpp ../hle/src/IsoFs.cpp ../hle/src/IsoSourceFile.cpp)
  target_include_directories(gsr_test_scene_models PRIVATE include src ../hle/include "${DRAKAN_PS2RECOMP_DIR}/ps2xRuntime/src/lib" "${DRAKAN_PS2RECOMP_DIR}/ps2xRuntime/include")
  if(NOT TARGET drakan::common) # standalone configure
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../common" common)
  endif()
  target_link_libraries(gsr_test_scene_models PRIVATE drakan::common) # ../hle/src/IsoFs.cpp includes common/Text.h
  if(MSVC)
    target_compile_options(gsr_test_scene_models PRIVATE /UNDEBUG)
  else()
    target_compile_options(gsr_test_scene_models PRIVATE -UNDEBUG)
  endif()
  add_test(NAME model_motion COMMAND gsr_test_model_motion)
  add_test(NAME image_upload COMMAND gsr_test_image_upload)
  add_test(NAME mem_stamp COMMAND gsr_test_mem_stamp)
  add_test(NAME scene_models COMMAND gsr_test_scene_models)
  add_test(NAME precise_sleep COMMAND gsr_test_precise_sleep)
  add_test(NAME rt_readback COMMAND gsr_test_rt_readback)
  add_test(NAME temporal_presentation COMMAND gsr_test_temporal_presentation)
  add_test(NAME ray_status COMMAND gsr_test_ray_status)
  add_test(NAME ray_pass_loader COMMAND gsr_test_ray_pass_loader)
  set_tests_properties(ray_pass_loader PROPERTIES TIMEOUT 60)
  add_test(NAME ray_water COMMAND gsr_test_ray_water)
  set_tests_properties(ray_water PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)
  add_test(NAME ray_water_lost_signal COMMAND gsr_test_ray_water --lost-signal)
  set_tests_properties(ray_water_lost_signal PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
  add_test(NAME ray_water_cache_check COMMAND gsr_test_ray_water --cache-check)
  set_tests_properties(ray_water_cache_check PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  add_test(NAME ray_water_foam_band COMMAND gsr_test_ray_water --foam-band)
  set_tests_properties(ray_water_foam_band PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
  add_test(NAME rt_upload COMMAND gsr_test_rt_upload)
  add_test(NAME rt_texture_source COMMAND gsr_test_rt_texture_source)
  add_test(NAME rt_sync_rows COMMAND gsr_test_rt_sync_rows)
  add_test(NAME draw_state_cache COMMAND gsr_test_draw_state_cache)
  add_test(NAME packed_strips COMMAND gsr_test_packed_strips)
  add_test(NAME draw_join COMMAND gsr_test_draw_join)
  add_test(NAME motion_coverage COMMAND gsr_test_motion_coverage)
  add_test(NAME terrain_detail COMMAND gsr_test_terrain_detail)
  add_test(NAME material_detail COMMAND gsr_test_material_detail)
  add_test(NAME rt_upload_gpu COMMAND gsr_test_rt_upload_gpu)
  add_test(NAME vertex_program COMMAND gsr_test_vertex_program)
  add_test(NAME vertex_program_history COMMAND gsr_test_vertex_program_history)
  set_tests_properties(vertex_program_history PROPERTIES TIMEOUT 600)
  add_test(NAME vertex_program_history_warp COMMAND gsr_test_vertex_program_history)
  set_tests_properties(vertex_program_history_warp PROPERTIES TIMEOUT 900 ENVIRONMENT "GSR_VP_WARP=1")
  add_test(NAME motion_segments COMMAND gsr_test_motion_segments)
  add_test(NAME upscale_render_size COMMAND gsr_test_upscale_render_size)
  add_test(NAME ray_water_tiles COMMAND gsr_test_ray_water_tiles)
  add_test(NAME gpu_pass_stats COMMAND gsr_test_gpu_pass_stats)
  add_test(NAME alpha_pipeline COMMAND gsr_test_alpha_pipeline)
  add_test(NAME hud_page COMMAND gsr_test_hud_page)
  add_test(NAME title_backdrop COMMAND gsr_test_title_backdrop)
  add_test(NAME texture_decode COMMAND gsr_test_texture_decode)
  add_test(NAME palette_hd COMMAND gsr_test_palette_hd)
  set_tests_properties(texture_decode PROPERTIES TIMEOUT 180)
  add_test(NAME rt_sampling COMMAND gsr_test_rt_sampling)
  # Creates a software (WARP) D3D11 device; the flag keeps direct invocations from touching a device by accident.
  add_test(NAME rt_sampling_pixels COMMAND gsr_test_rt_sampling_pixels --run-warp)
  set_tests_properties(rt_sampling_pixels PROPERTIES TIMEOUT 120)
  add_test(NAME sprite_footprint COMMAND gsr_test_sprite_footprint)
  add_test(NAME sr_sharpness COMMAND gsr_test_sr_sharpness)
  add_test(NAME motion_history COMMAND gsr_test_motion_history)
  add_test(NAME motion_shader COMMAND gsr_test_motion_shader)
  add_test(NAME stretch_depth COMMAND gsr_test_stretch_depth)
  set_tests_properties(stretch_depth PROPERTIES TIMEOUT 30)
  add_test(NAME nr_guides COMMAND gsr_test_nr_guides)
  add_test(NAME swizzle COMMAND gsr_test_swizzle)
  add_test(NAME synthetic COMMAND gsr_test_synthetic)
  # Replays a local GS capture (build/captures/gscap_*.bin, never committed); exits 77 (skipped) when it is absent.
  add_test(NAME live COMMAND gsr_test_live)
  set_tests_properties(live PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
endif()

# A vertex-program record draws exactly what the packets of the microprogram draw (tests/test_vertex_records.cpp):
# whole frames and depth, every evaluation mode of the control word, the toggle and the fallback counters, on
# Direct3D 11 and on the WebGPU backend over Vulkan and Direct3D 12. 77 = no hardware adapter of that kind.
if(GSR_BUILD_TESTS)
  add_executable(gsr_test_vertex_records tests/test_vertex_records.cpp)
  target_link_libraries(gsr_test_vertex_records PRIVATE gsr)
  target_include_directories(gsr_test_vertex_records PRIVATE src)
  add_test(NAME vertex_records COMMAND gsr_test_vertex_records)
  set_tests_properties(vertex_records PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
  if(TARGET gsr_webgpu)
    add_executable(gsr_test_vertex_records_webgpu tests/test_vertex_records.cpp)
    target_link_libraries(gsr_test_vertex_records_webgpu PRIVATE gsr_webgpu)
    target_compile_definitions(gsr_test_vertex_records_webgpu PRIVATE GSR_TEST_WEBGPU=1)
    target_include_directories(gsr_test_vertex_records_webgpu PRIVATE src)
    drakan_stage_webgpu(gsr_test_vertex_records_webgpu)
    add_test(NAME vertex_records_webgpu_vulkan COMMAND gsr_test_vertex_records_webgpu --gpu-api vulkan)
    add_test(NAME vertex_records_webgpu_d3d12 COMMAND gsr_test_vertex_records_webgpu --gpu-api d3d12)
    set_tests_properties(vertex_records_webgpu_vulkan vertex_records_webgpu_d3d12 PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 900)
    # a device lost while the shader draws records: the counted fallback and an orderly end
    add_test(NAME vertex_records_device_loss_vulkan COMMAND gsr_test_vertex_records_webgpu --device-loss --gpu-api vulkan)
    add_test(NAME vertex_records_device_loss_d3d12 COMMAND gsr_test_vertex_records_webgpu --device-loss --gpu-api d3d12)
    set_tests_properties(vertex_records_device_loss_vulkan vertex_records_device_loss_d3d12 PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 300)
  endif()
endif()

# Project warning flags for every test / tool executable defined above.
get_directory_property(GSR_DIR_TARGETS BUILDSYSTEM_TARGETS)
foreach(tgt IN LISTS GSR_DIR_TARGETS)
  get_target_property(tgt_type ${tgt} TYPE)
  if(tgt_type STREQUAL "EXECUTABLE")
    target_link_libraries(${tgt} PRIVATE drakan::options)
  endif()
endforeach()
