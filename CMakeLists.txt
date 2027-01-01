cmake_minimum_required(VERSION 3.26)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(SixGunsHost LANGUAGES C CXX RC)
if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64")
  message(FATAL_ERROR "Use MSVC targeting Windows x64")
endif()

set(packages "${CMAKE_SOURCE_DIR}/build/packages")
set(deps "${CMAKE_BINARY_DIR}/deps")
function(unpack archive digest)
  set(src "${packages}/${archive}")
  if(NOT EXISTS "${src}")
    message(FATAL_ERROR "Missing ${src}. Fetch pinned dependencies with Build.ps1")
  endif()
  file(SHA256 "${src}" actual)
  if(NOT actual STREQUAL digest)
    message(FATAL_ERROR "SHA256 mismatch: ${archive}")
  endif()
  if(NOT EXISTS "${deps}/${digest}.ready")
    file(ARCHIVE_EXTRACT INPUT "${src}" DESTINATION "${deps}")
    file(WRITE "${deps}/${digest}.ready" "${archive}")
  endif()
endfunction()
unpack(zlib-1.4.tar.gz 02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584)

set(zdir "${deps}/zlib-1.4")
add_library(sg_inflate STATIC ${zdir}/adler32.c ${zdir}/crc32.c ${zdir}/inffast.c
  ${zdir}/inflate.c ${zdir}/inftrees.c ${zdir}/uncompr.c ${zdir}/zutil.c)
target_include_directories(sg_inflate SYSTEM PUBLIC "${zdir}")
set(host_sources
    src/desktop.cpp src/display.cpp src/menu.cpp src/pc_input.cpp src/playback.cpp
    src/android.cpp src/bootstrap.cpp src/dalvik.cpp src/dex.cpp src/jni.cpp src/json.cpp
    src/lifecycle.cpp src/presentation.cpp src/scheduler.cpp src/thread.cpp
    src/archive.cpp src/elf.cpp src/guest_files.cpp src/platform.cpp src/profile.cpp src/streams.cpp
    src/arc_host.cpp src/cpu.cpp src/graphics.cpp src/hot.cpp)
add_library(sg-core OBJECT ${host_sources} src/resources.rc)

# The target always checks the cache manifest. Identical objects and headers
# keep their timestamps, including a rebuild in another Ninja directory.
if(NOT SG_AOT_PYTHON)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  set(SG_AOT_PYTHON "${Python3_EXECUTABLE}")
endif()
set(aotdir "${CMAKE_BINARY_DIR}/aot")
set(aotobj "${aotdir}/math.obj")
add_custom_target(sg-aot
    COMMAND "${SG_AOT_PYTHON}" -B "${CMAKE_SOURCE_DIR}/tools/aot_build.py"
      --compiler "${CMAKE_CXX_COMPILER}" --config "$<CONFIG>" --dest "${aotdir}"
    BYPRODUCTS "${aotobj}" "${aotdir}/math.inc" "${aotdir}/manifest.json" "${aotdir}/player.ico"
    VERBATIM)
set_source_files_properties("${aotobj}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
add_dependencies(sg-core sg-aot)
target_include_directories(sg-core PRIVATE "${aotdir}" PUBLIC "${CMAKE_SOURCE_DIR}/third_party/androidrecomp")
add_custom_target(sg-arc
  COMMAND "${SG_AOT_PYTHON}" -B "${CMAKE_SOURCE_DIR}/tools/arc_flows.py" "${aotdir}/arc_flows.inc"
  BYPRODUCTS "${aotdir}/arc_flows.inc" "${aotdir}/arc_targets.inc"
  VERBATIM)
add_dependencies(sg-arc sg-aot)
add_dependencies(sg-core sg-arc)
add_library(arc-support STATIC third_party/androidrecomp/arm64_runtime.c)
target_compile_options(arc-support PRIVATE /std:c11 /utf-8)
target_link_libraries(sg-core PUBLIC arc-support)
target_include_directories(sg-core PUBLIC src)
# Some localized MSVC installations emit an unrecognised /showIncludes
# prefix. Track shared layouts and nested .inl files explicitly as a fallback.
# APPEND preserves dependencies on generated headers and Windows resources.
function(track_includes source)
  foreach(path IN LISTS ARGN)
    get_filename_component(absolute "${path}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    set_property(SOURCE "${source}" APPEND PROPERTY OBJECT_DEPENDS "${absolute}")
  endforeach()
endfunction()
file(GLOB host_headers CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.hpp")
set_property(SOURCE src/windows.cpp ${host_sources} APPEND PROPERTY OBJECT_DEPENDS
    ${host_headers} "${CMAKE_SOURCE_DIR}/third_party/androidrecomp/arm64_context.h")
track_includes(src/resources.rc src/resource.h "${aotdir}/player.ico")
track_includes(src/desktop.cpp src/resource.h)
track_includes(src/menu.cpp src/store.inl)
track_includes(src/hot.cpp src/aot.inl src/collect.inl src/decoder.inl src/entity_batch.inl
    src/game.inl src/index_batch.inl src/record_batch.inl src/save_batch.inl
    src/scene.inl src/settlement.inl src/sprite.inl src/text_batch.inl src/ui_batch.inl
    src/visibility.inl "${aotdir}/math.inc")
track_includes(src/arc_host.cpp src/arc_callbacks.inl src/arc_scene.inl src/visibility.inl
    "${aotdir}/math.inc" "${aotdir}/arc_targets.inc" "${aotdir}/arc_flows.inc")
track_includes(src/graphics.cpp src/display_pass.inl src/enhance.inl src/etc_compute.inl src/frame_jobs.inl
    src/frame_limit.inl src/glsl.inl src/motion.inl src/motion_record.inl src/motion_render.inl
    src/pipeline_hints.inl src/render_jobs.inl src/shader_jobs.inl src/shaders.inl src/smaa.inl
    src/targets.inl src/xess_render.inl src/xess_runtime.inl src/xess_targets.inl
    third_party/smaa/AreaTex.h third_party/smaa/SearchTex.h)
track_includes(src/cpu.cpp src/cpu_static.inl)
set_property(SOURCE ${host_sources} APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/src/static_abi.h")

target_compile_features(sg-core PUBLIC cxx_std_20)
target_compile_definitions(sg-core PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(sg-core PUBLIC "$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4;/permissive->")
# Prefer compact code in startup and window management.
# Keep the per-frame math, static execution and graphics paths at /O2.
set_property(SOURCE src/archive.cpp src/bootstrap.cpp src/elf.cpp src/dex.cpp src/dalvik.cpp
    src/desktop.cpp src/profile.cpp src/windows.cpp src/json.cpp
    src/jni.cpp src/guest_files.cpp src/streams.cpp src/playback.cpp src/presentation.cpp
    APPEND PROPERTY COMPILE_OPTIONS "$<$<CONFIG:Release>:/Os>")
target_link_libraries(sg-core PUBLIC sg_inflate bcrypt crypt32 windowsapp d3d12 dxgi d3dcompiler ole32 user32 gdi32 xaudio2)
set(staticlib "${CMAKE_SOURCE_DIR}/build/static-image/sg-static.lib")
add_custom_command(OUTPUT "${staticlib}"
  COMMAND "${SG_AOT_PYTHON}" -B "${CMAKE_SOURCE_DIR}/tools/static_image.py" --jobs 8
  DEPENDS tools/arc_image.py tools/static_image.py src/static_abi.h src/hot.cpp
    third_party/androidrecomp/lifter.py third_party/androidrecomp/arm64_context.h
  VERBATIM)
add_custom_target(sg-static DEPENDS "${staticlib}")
set(extra "${aotdir}/static_targets.c")
set(leaves "${aotdir}/static_leaves.c")
add_custom_command(OUTPUT "${extra}" "${leaves}"
  COMMAND "${SG_AOT_PYTHON}" -B "${CMAKE_SOURCE_DIR}/tools/static_targets.py" "${extra}" "${leaves}"
  DEPENDS "${staticlib}" tools/static_targets.py tools/static_image.py tools/arc_image.py tools/translate_arc.py VERBATIM)
add_library(sg-addresses STATIC "${extra}" "${leaves}")
target_include_directories(sg-addresses PRIVATE src third_party/androidrecomp)
target_compile_options(sg-addresses PRIVATE /std:c11 /utf-8 /bigobj /fp:precise)
# Imported C callbacks may throw a checked guest exception.
string(REPLACE "/EHsc" "/EHs" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
target_link_libraries(sg-core PUBLIC "${staticlib}" sg-addresses)
set(SG_XESS_SDK "${CMAKE_SOURCE_DIR}/sdk/XeSS-SDK-3.0.2" CACHE PATH "Intel XeSS SDK 3.0.2")
set_property(SOURCE src/graphics.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${SG_XESS_SDK}/inc")
foreach(dll libxess libxess_fg libxell)
  configure_file("${SG_XESS_SDK}/bin/${dll}.dll" "${CMAKE_CURRENT_BINARY_DIR}/${dll}.dll" COPYONLY)
endforeach()
foreach(notice LICENSE.txt third-party-programs.txt)
  configure_file("${SG_XESS_SDK}/${notice}" "${CMAKE_CURRENT_BINARY_DIR}/XeSS-${notice}" COPYONLY)
endforeach()
find_program(SG_FXC fxc REQUIRED)
set(smaa_dir "${CMAKE_SOURCE_DIR}/third_party/smaa")
foreach(entry ScreenVS EdgesPS WeightsPS BlendPS)
  if(entry STREQUAL "ScreenVS")
    set(profile vs_5_0)
  else()
    set(profile ps_5_0)
  endif()
  set(shader_header "${CMAKE_CURRENT_BINARY_DIR}/smaa/${entry}.inc")
  add_custom_command(OUTPUT "${shader_header}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/smaa"
    COMMAND "${SG_FXC}" /nologo /O3 /T ${profile} /E ${entry} /Vn ${entry} /Fh "${shader_header}"
            "${CMAKE_SOURCE_DIR}/src/antialias.hlsl"
    DEPENDS src/antialias.hlsl "${smaa_dir}/SMAA.hlsl" VERBATIM)
  set_property(SOURCE src/graphics.cpp APPEND PROPERTY OBJECT_DEPENDS "${shader_header}")
endforeach()
target_include_directories(sg-core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/smaa")
foreach(entry DepthPrefilterCS GtaoSscsCS DenoiseAoCS CompositeTonemapCS)
  set(enh_header "${CMAKE_CURRENT_BINARY_DIR}/enhance/${entry}.inc")
  add_custom_command(OUTPUT "${enh_header}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/enhance"
    COMMAND "${SG_FXC}" /nologo /O3 /T cs_5_0 /E ${entry} /Vn ${entry} /Fh "${enh_header}"
            "${CMAKE_SOURCE_DIR}/src/enhance.hlsl"
    DEPENDS src/enhance.hlsl VERBATIM)
  set_property(SOURCE src/graphics.cpp APPEND PROPERTY OBJECT_DEPENDS "${enh_header}")
endforeach()
target_include_directories(sg-core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/enhance")

add_executable(SixGuns-PC WIN32 src/windows.cpp "${aotobj}")
target_link_libraries(SixGuns-PC PRIVATE sg-core)
add_dependencies(SixGuns-PC sg-static)
