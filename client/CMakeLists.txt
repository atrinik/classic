cmake_minimum_required(VERSION 3.21)

if (NOT ATRINIK_INTEGRATED_BUILD)
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AtrinikVersion.cmake")
        set(ATRINIK_VERSION_MODULE
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AtrinikVersion.cmake")
    else ()
        file(REAL_PATH "${CMAKE_CURRENT_LIST_FILE}" ATRINIK_COMPONENT_CMAKE_FILE)
        get_filename_component(ATRINIK_COMPONENT_SOURCE_DIR
            "${ATRINIK_COMPONENT_CMAKE_FILE}" DIRECTORY)
        set(ATRINIK_VERSION_MODULE
            "${ATRINIK_COMPONENT_SOURCE_DIR}/../cmake/AtrinikVersion.cmake")
    endif ()
    include("${ATRINIK_VERSION_MODULE}")
    get_filename_component(ATRINIK_CMAKE_MODULE_DIR "${ATRINIK_VERSION_MODULE}" DIRECTORY)
    include("${ATRINIK_CMAKE_MODULE_DIR}/AtrinikLLVM.cmake")
    unset(ATRINIK_CMAKE_MODULE_DIR)
    unset(ATRINIK_VERSION_MODULE)
    unset(ATRINIK_COMPONENT_CMAKE_FILE)
    unset(ATRINIK_COMPONENT_SOURCE_DIR)
    atrinik_resolve_version(ATRINIK_SOURCE_VERSION)
    atrinik_initialize_llvm_toolchain()
    project(atrinik-client VERSION "${ATRINIK_SOURCE_VERSION}" LANGUAGES C)
    atrinik_require_llvm()
    atrinik_initialize_version_metadata()
endif ()

include(CTest)
include(FetchContent)
find_package(Python3 3.11 COMPONENTS Interpreter REQUIRED)

option(ATRINIK_GPU_CONFORMANCE_REQUIRED
    "Require a runnable supported GPU for the production conformance test" OFF)

set(ATRINIK_GPU_CONTENT_RUNTIME_DIR "" CACHE PATH
    "Optional staged content runtime for GPU fixture provenance checks")

set(ATRINIK_GPU_SHADER_DIRECTORY "" CACHE PATH
    "Optional directory containing a pre-generated, validated GPU shader cohort")
set(ATRINIK_DXC_EXECUTABLE "" CACHE FILEPATH
    "DirectX Shader Compiler used to generate GPU shaders")
set(ATRINIK_SPIRV_CROSS_EXECUTABLE "" CACHE FILEPATH
    "SPIRV-Cross executable used to generate Metal shaders")
set(ATRINIK_DXC_LIBRARY_DIRECTORY "" CACHE PATH
    "Optional directory containing the DXC shared libraries")
set(ATRINIK_GPU_SHADER_MANIFEST
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SHA256SUMS")
set(ATRINIK_GPU_SHADER_HEADER "${CMAKE_CURRENT_BINARY_DIR}/src/include/gpu_shader_data.h")
file(SHA256 "${ATRINIK_GPU_SHADER_MANIFEST}" ATRINIK_GPU_SHADER_COHORT)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${ATRINIK_GPU_SHADER_MANIFEST}")
set(ATRINIK_GPU_SHADER_NAMES
    final_fragment final_vertex
    light_fragment light_vertex
    world_clear_fragment world_fragment world_transparent_fragment world_vertex)
set(ATRINIK_GPU_SHADER_ARTIFACTS)
foreach (name IN LISTS ATRINIK_GPU_SHADER_NAMES)
    foreach (extension IN ITEMS dxil msl spv)
        list(APPEND ATRINIK_GPU_SHADER_ARTIFACTS "${name}.${extension}")
    endforeach ()
endforeach ()

if (ATRINIK_GPU_SHADER_DIRECTORY)
    get_filename_component(ATRINIK_GPU_SHADER_DIRECTORY
        "${ATRINIK_GPU_SHADER_DIRECTORY}" ABSOLUTE)
    set(ATRINIK_GPU_SHADER_OUTPUTS)
    foreach (artifact IN LISTS ATRINIK_GPU_SHADER_ARTIFACTS)
        list(APPEND ATRINIK_GPU_SHADER_OUTPUTS
            "${ATRINIK_GPU_SHADER_DIRECTORY}/${artifact}")
    endforeach ()
    list(APPEND ATRINIK_GPU_SHADER_OUTPUTS
        "${ATRINIK_GPU_SHADER_DIRECTORY}/SHA256SUMS")
else ()
    set(ATRINIK_GPU_SHADER_DIRECTORY
        "${CMAKE_CURRENT_BINARY_DIR}/shaders/generated")
    if (NOT ATRINIK_DXC_EXECUTABLE)
        find_program(ATRINIK_DXC_DISCOVERED_EXECUTABLE NAMES dxc
            HINTS "${CMAKE_CURRENT_SOURCE_DIR}/build/gpu-shader-toolchain/dxc/bin")
        set(ATRINIK_DXC_EXECUTABLE "${ATRINIK_DXC_DISCOVERED_EXECUTABLE}"
            CACHE FILEPATH "DirectX Shader Compiler used to generate GPU shaders" FORCE)
    endif ()
    if (NOT ATRINIK_SPIRV_CROSS_EXECUTABLE)
        find_program(ATRINIK_SPIRV_CROSS_DISCOVERED_EXECUTABLE NAMES spirv-cross
            HINTS "${CMAKE_CURRENT_SOURCE_DIR}/build/gpu-shader-toolchain/spirv-cross/bin")
        set(ATRINIK_SPIRV_CROSS_EXECUTABLE
            "${ATRINIK_SPIRV_CROSS_DISCOVERED_EXECUTABLE}" CACHE FILEPATH
            "SPIRV-Cross executable used to generate Metal shaders" FORCE)
    endif ()
    if (NOT ATRINIK_DXC_EXECUTABLE OR NOT ATRINIK_SPIRV_CROSS_EXECUTABLE)
        message(FATAL_ERROR
            "GPU shader build tools are unavailable. Install dxc and spirv-cross, "
            "run client/tools/prepare_gpu_shader_toolchain.py, or set "
            "ATRINIK_GPU_SHADER_DIRECTORY to a generated cohort.")
    endif ()
    if (NOT ATRINIK_DXC_LIBRARY_DIRECTORY AND
            EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/build/gpu-shader-toolchain/dxc/lib")
        set(ATRINIK_DXC_LIBRARY_DIRECTORY
            "${CMAKE_CURRENT_SOURCE_DIR}/build/gpu-shader-toolchain/dxc/lib")
    endif ()
    set(ATRINIK_GPU_SHADER_OUTPUTS)
    foreach (artifact IN LISTS ATRINIK_GPU_SHADER_ARTIFACTS)
        list(APPEND ATRINIK_GPU_SHADER_OUTPUTS
            "${ATRINIK_GPU_SHADER_DIRECTORY}/${artifact}")
    endforeach ()
    list(APPEND ATRINIK_GPU_SHADER_OUTPUTS
        "${ATRINIK_GPU_SHADER_DIRECTORY}/SHA256SUMS")
    set(ATRINIK_GPU_SHADER_GENERATOR_COMMAND)
    if (ATRINIK_DXC_LIBRARY_DIRECTORY)
        if (APPLE)
            list(APPEND ATRINIK_GPU_SHADER_GENERATOR_COMMAND
                "${CMAKE_COMMAND}" -E env
                "DYLD_LIBRARY_PATH=${ATRINIK_DXC_LIBRARY_DIRECTORY}:$ENV{DYLD_LIBRARY_PATH}")
        elseif (UNIX)
            list(APPEND ATRINIK_GPU_SHADER_GENERATOR_COMMAND
                "${CMAKE_COMMAND}" -E env
                "LD_LIBRARY_PATH=${ATRINIK_DXC_LIBRARY_DIRECTORY}:$ENV{LD_LIBRARY_PATH}")
        endif ()
    endif ()
    list(APPEND ATRINIK_GPU_SHADER_GENERATOR_COMMAND
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_gpu_shaders.sh"
        "${ATRINIK_DXC_EXECUTABLE}"
        "${ATRINIK_SPIRV_CROSS_EXECUTABLE}"
        "${ATRINIK_GPU_SHADER_DIRECTORY}")
    add_custom_command(
        OUTPUT ${ATRINIK_GPU_SHADER_OUTPUTS}
        COMMAND ${ATRINIK_GPU_SHADER_GENERATOR_COMMAND}
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/map.hlsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/sprite_effect_abi.inc"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_gpu_shaders.sh"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/write_gpu_shader_manifest.py"
            "${ATRINIK_DXC_EXECUTABLE}"
            "${ATRINIK_SPIRV_CROSS_EXECUTABLE}"
        COMMENT "Compiling Atrinik GPU shaders"
        VERBATIM)
endif ()

add_custom_command(
    OUTPUT "${ATRINIK_GPU_SHADER_HEADER}"
    COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_gpu_shaders.py"
        --input "${ATRINIK_GPU_SHADER_DIRECTORY}"
        --manifest "${ATRINIK_GPU_SHADER_MANIFEST}"
        --output "${ATRINIK_GPU_SHADER_HEADER}"
    DEPENDS
        ${ATRINIK_GPU_SHADER_OUTPUTS}
        "${ATRINIK_GPU_SHADER_MANIFEST}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_gpu_shaders.py"
    COMMENT "Embedding validated Atrinik GPU shaders"
    VERBATIM)
add_custom_target(atrinik-gpu-shaders DEPENDS "${ATRINIK_GPU_SHADER_HEADER}")

function(atrinik_find_root_document output filename)
    file(REAL_PATH "${CMAKE_CURRENT_LIST_FILE}" ATRINIK_REAL_CMAKE_FILE)
    get_filename_component(ATRINIK_REAL_SOURCE_DIR
        "${ATRINIK_REAL_CMAKE_FILE}" DIRECTORY)
    foreach (candidate
            "${CMAKE_CURRENT_SOURCE_DIR}/${filename}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../${filename}"
            "${ATRINIK_REAL_SOURCE_DIR}/${filename}"
            "${ATRINIK_REAL_SOURCE_DIR}/../${filename}")
        if (EXISTS "${candidate}")
            file(REAL_PATH "${candidate}" resolved)
            set(${output} "${resolved}" PARENT_SCOPE)
            return()
        endif ()
    endforeach ()
    message(FATAL_ERROR "Cannot locate required root document: ${filename}")
endfunction()

atrinik_find_root_document(ATRINIK_LICENSE_FILE LICENSE.md)
atrinik_find_root_document(ATRINIK_ATTRIBUTIONS_FILE ATTRIBUTIONS.md)

option(ENABLE_WARNING_ERRORS "Treat compiler warnings as errors" ON)
option(ENABLE_SANITIZERS "Enable address and undefined-behavior sanitizers" OFF)
option(ENABLE_COVERAGE "Enable native LLVM coverage instrumentation" OFF)
set(PACKAGE_TYPE "none" CACHE STRING "Package type (none, appimage, deb, rpm, nsis, or zip)")
set(ATRINIK_DISCORD_APPLICATION_ID_FILE "" CACHE FILEPATH
    "Optional file containing the public Discord Application ID")

if (ATRINIK_DISCORD_APPLICATION_ID_FILE)
    if (NOT EXISTS "${ATRINIK_DISCORD_APPLICATION_ID_FILE}")
        message(FATAL_ERROR "ATRINIK_DISCORD_APPLICATION_ID_FILE does not exist")
    endif ()
    file(STRINGS "${ATRINIK_DISCORD_APPLICATION_ID_FILE}"
        ATRINIK_DISCORD_APPLICATION_ID_LINES LIMIT_COUNT 2)
    list(LENGTH ATRINIK_DISCORD_APPLICATION_ID_LINES
        ATRINIK_DISCORD_APPLICATION_ID_LINE_COUNT)
    if (NOT ATRINIK_DISCORD_APPLICATION_ID_LINE_COUNT EQUAL 1)
        message(FATAL_ERROR "Discord Application ID file must contain exactly one line")
    endif ()
    list(GET ATRINIK_DISCORD_APPLICATION_ID_LINES 0
        ATRINIK_DISCORD_APPLICATION_ID_VALUE)
    string(LENGTH "${ATRINIK_DISCORD_APPLICATION_ID_VALUE}"
        ATRINIK_DISCORD_APPLICATION_ID_LENGTH)
    if (ATRINIK_DISCORD_APPLICATION_ID_LENGTH LESS 1 OR
            ATRINIK_DISCORD_APPLICATION_ID_LENGTH GREATER 20 OR
            NOT ATRINIK_DISCORD_APPLICATION_ID_VALUE MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR "Discord Application ID file is invalid")
    endif ()
    if (ATRINIK_DISCORD_APPLICATION_ID_LENGTH EQUAL 20 AND
            ATRINIK_DISCORD_APPLICATION_ID_VALUE STRGREATER "18446744073709551615")
        message(FATAL_ERROR "Discord Application ID exceeds uint64 range")
    endif ()
    set(ATRINIK_DISCORD_APPLICATION_ID_NORMALIZED
        "${CMAKE_CURRENT_BINARY_DIR}/discord-application-id")
    file(WRITE "${ATRINIK_DISCORD_APPLICATION_ID_NORMALIZED}"
        "${ATRINIK_DISCORD_APPLICATION_ID_VALUE}\n")
    unset(ATRINIK_DISCORD_APPLICATION_ID_LINES)
endif ()

if (MINGW)
    set(PLUGIN_SUFFIX ".dll")
    add_compile_definitions(HAVE_STRUCT_TIMESPEC NOCRYPT __USE_MINGW_ANSI_STDIO=0)
else ()
    set(LINUX true)
    set(PLUGIN_SUFFIX ".so")
endif ()

function(atrinik_configure_target target)
    target_compile_features(${target} PRIVATE c_std_17)
    target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
    atrinik_apply_version_metadata(${target})
    if (CMAKE_C_COMPILER_ID STREQUAL "Clang")
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wno-unused-parameter -fno-common)
        if (ENABLE_WARNING_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif ()
    endif ()
    if (ENABLE_SANITIZERS)
        if (MINGW OR NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
            message(FATAL_ERROR "ENABLE_SANITIZERS requires native Clang")
        endif ()
        target_compile_options(${target} PRIVATE
            -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE
            -fsanitize=address,undefined -fno-omit-frame-pointer)
    endif ()
    if (ENABLE_COVERAGE)
        get_target_property(target_type ${target} TYPE)
        if (CMAKE_C_COMPILER_ID STREQUAL "Clang" AND NOT MINGW)
            target_compile_options(${target} PRIVATE
                -fprofile-instr-generate -fcoverage-mapping -fprofile-update=atomic
                -funique-internal-linkage-names -O0 -g)
            if (target_type MATCHES "^(EXECUTABLE|MODULE_LIBRARY|SHARED_LIBRARY)$")
                target_link_options(${target} PRIVATE -fprofile-instr-generate)
            endif ()
        else ()
            message(FATAL_ERROR "ENABLE_COVERAGE requires native Clang")
        endif ()
    endif ()
endfunction()

if (NOT FETCHCONTENT_SOURCE_DIR_ATRINIK_PROTOCOL)
    foreach (candidate
            "${CMAKE_CURRENT_SOURCE_DIR}/../protocol"
            "${CMAKE_CURRENT_SOURCE_DIR}/dependencies/protocol")
        if (EXISTS "${candidate}/CMakeLists.txt")
            file(REAL_PATH "${candidate}" resolved)
            set(FETCHCONTENT_SOURCE_DIR_ATRINIK_PROTOCOL "${resolved}"
                CACHE PATH "Atrinik protocol source" FORCE)
            break()
        endif ()
    endforeach ()
endif ()
if (NOT FETCHCONTENT_SOURCE_DIR_ATRINIK_PROTOCOL)
    message(FATAL_ERROR
        "Classic protocol source is required: use the sibling protocol/ tree, "
        "the packaged dependencies/protocol tree, or "
        "FETCHCONTENT_SOURCE_DIR_ATRINIK_PROTOCOL")
endif ()
if (NOT FETCHCONTENT_SOURCE_DIR_LIBATRINIK)
    foreach (candidate
            "${CMAKE_CURRENT_SOURCE_DIR}/../libatrinik"
            "${CMAKE_CURRENT_SOURCE_DIR}/dependencies/libatrinik")
        if (EXISTS "${candidate}/CMakeLists.txt")
            file(REAL_PATH "${candidate}" resolved)
            set(FETCHCONTENT_SOURCE_DIR_LIBATRINIK "${resolved}"
                CACHE PATH "libatrinik source" FORCE)
            break()
        endif ()
    endforeach ()
endif ()

if (NOT TARGET Atrinik::Protocol)
    FetchContent_Declare(atrinik_protocol
        SOURCE_DIR "${FETCHCONTENT_SOURCE_DIR_ATRINIK_PROTOCOL}")
    FetchContent_MakeAvailable(atrinik_protocol)
endif ()
file(STRINGS
    "${atrinik_protocol_SOURCE_DIR}/generated/c/include/atrinik/protocol/game_commands.h"
    ATRINIK_PROTOCOL_VERSION_LINE REGEX "^#define ATRINIK_PROTOCOL_VERSION [0-9]+U$")
if (NOT ATRINIK_PROTOCOL_VERSION_LINE MATCHES " 1085U$")
    message(FATAL_ERROR "Client requires classic game protocol v1085")
endif ()
if (NOT TARGET Atrinik::Core)
    set(LIBATRINIK_PACKAGE_LAYOUT ON CACHE BOOL "" FORCE)
    if (NOT FETCHCONTENT_SOURCE_DIR_LIBATRINIK OR
            NOT EXISTS "${FETCHCONTENT_SOURCE_DIR_LIBATRINIK}/CMakeLists.txt")
        message(FATAL_ERROR
            "Matching Classic libatrinik source is required: use the sibling "
            "libatrinik/ tree, the packaged dependencies/libatrinik tree, or "
            "FETCHCONTENT_SOURCE_DIR_LIBATRINIK. Historical standalone libatrinik "
            "releases lack the current Classic access APIs.")
    endif ()
    FetchContent_Declare(libatrinik
        SOURCE_DIR "${FETCHCONTENT_SOURCE_DIR_LIBATRINIK}")
    FetchContent_MakeAvailable(libatrinik)
endif ()

set(EXECUTABLE atrinik)
set(PACKAGE_NAME "Atrinik Client")

# SDL3 is required to run the client. Use its exported CMake targets so Linux
# and MinGW builds share the same dependency contract.
find_package(SDL3 3.4 CONFIG REQUIRED)
set(HAVE_SDL true)

# SDL_image is also required, otherwise no bitmaps or map images could be
# displayed.
find_package(SDL3_image 3.2 CONFIG REQUIRED)
if (SDLIMAGE_BACKEND_WIC)
    message(FATAL_ERROR
        "The asynchronous face loader requires a thread-safe SDL_image backend; WIC uses "
        "process-global COM state and is not supported")
endif ()
set(HAVE_SDL_IMAGE true)

# SDL_ttf is used for all text drawing, so it's required.
find_package(SDL3_ttf 3.2 CONFIG REQUIRED)
set(HAVE_SDL_TTF true)

# LibXML2 is required.
find_package(LibXml2 REQUIRED)
find_package(OpenSSL 3.5 REQUIRED)

# Sound effects and music are core client functionality on every platform.
find_package(SDL3_mixer 3.2.4 CONFIG REQUIRED)
set(HAVE_SDL_MIXER true)

# Add sources.
include(src/cmake.txt)

if (MINGW)
    ADD_CUSTOM_COMMAND(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/atrinikrc.o
            COMMAND ${CMAKE_RC_COMPILER} -I${CMAKE_CURRENT_SOURCE_DIR}
            -i${CMAKE_CURRENT_SOURCE_DIR}/atrinik.rc
            -o ${CMAKE_CURRENT_BINARY_DIR}/atrinikrc.o
            VERBATIM)
    SET(SOURCES ${SOURCES} "${CMAKE_CURRENT_BINARY_DIR}/atrinikrc.o")
endif ()

# Compile the sources into an executable.
add_executable(${EXECUTABLE} WIN32 ${SOURCES})
include(cmake/SharedChatPilot.cmake)
if (PACKAGE_TYPE STREQUAL "appimage")
    set(ATRINIK_APPIMAGE_SOURCE_REVISION "" CACHE STRING
        "Exact source revision embedded in the AppImage identity")
    string(LENGTH "${ATRINIK_APPIMAGE_SOURCE_REVISION}" appimage_revision_length)
    if (NOT appimage_revision_length EQUAL 40 OR
            NOT ATRINIK_APPIMAGE_SOURCE_REVISION MATCHES "^[0-9a-f]+$")
        message(FATAL_ERROR "AppImage source revision must be a full lowercase Git SHA")
    endif ()
    # Numeric runtime version formatting need not retain a full version literal.
    # Keep one dedicated read-only record for static release inspection.
    set(appimage_identity "${CMAKE_CURRENT_BINARY_DIR}/appimage_identity.c")
    file(WRITE "${appimage_identity}"
        "/* Copyright 2026 The Atrinik Project; SPDX-License-Identifier: GPL-2.0-or-later */\n"
        "__attribute__((section(\".atrinik.identity\"), used))\n"
        "const char atrinik_appimage_identity[] =\n"
        "    \"ATRINIK_APPIMAGE_IDENTITY_V1\\0version=${PACKAGE_VERSION}\\0revision=${ATRINIK_APPIMAGE_SOURCE_REVISION}\";\n")
    target_sources(${EXECUTABLE} PRIVATE "${appimage_identity}")
    target_link_options(${EXECUTABLE} PRIVATE "LINKER:--undefined=atrinik_appimage_identity")
endif ()
add_dependencies(${EXECUTABLE} atrinik-gpu-shaders)
atrinik_configure_target(${EXECUTABLE})
target_compile_definitions(${EXECUTABLE} PRIVATE
    "ATRINIK_GPU_SHADER_COHORT=\"${ATRINIK_GPU_SHADER_COHORT}\""
    SDL_DISABLE_OLD_NAMES)
target_include_directories(${EXECUTABLE} BEFORE PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR}/src/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${LIBXML2_INCLUDE_DIR})

target_link_libraries(${EXECUTABLE} PRIVATE Atrinik::Core)

# Link all the available libraries.
target_link_libraries(${EXECUTABLE} PRIVATE
    SDL3::SDL3
    SDL3_image::SDL3_image
    SDL3_ttf::SDL3_ttf)
if (WIN32)
    target_link_libraries(${EXECUTABLE} PRIVATE d3d12 dxgi dxguid gdi32)
endif ()
if (TARGET LibXml2::LibXml2)
    target_link_libraries(${EXECUTABLE} PRIVATE LibXml2::LibXml2)
else ()
    target_link_libraries(${EXECUTABLE} PRIVATE ${LIBXML2_LIBRARIES})
endif ()

# Sound effects and music are required on every supported platform.
target_compile_definitions(${EXECUTABLE} PRIVATE HAVE_SDL_MIXER)
target_link_libraries(${EXECUTABLE} PRIVATE SDL3_mixer::SDL3_mixer)
if (MINGW)
    target_link_libraries(${EXECUTABLE} PRIVATE advapi32)
endif ()

if (MINGW)
    find_program(ATRINIK_LLVM_READOBJ NAMES llvm-readobj REQUIRED)
    if (NOT ATRINIK_LLVM_READOBJ)
        message(FATAL_ERROR
            "llvm-readobj is required to validate Windows client sound support")
    endif ()

    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/ci/stage_windows_runtime.py")
        set(ATRINIK_RUNTIME_HELPER "${CMAKE_CURRENT_SOURCE_DIR}/tools/ci/stage_windows_runtime.py")
    else ()
        set(ATRINIK_RUNTIME_HELPER "${CMAKE_CURRENT_SOURCE_DIR}/../tools/ci/stage_windows_runtime.py")
    endif ()

    add_custom_command(TARGET ${EXECUTABLE} POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            "-DATRINIK_READOBJ=${ATRINIK_LLVM_READOBJ}"
            "-DATRINIK_PYTHON=${Python3_EXECUTABLE}"
            "-DATRINIK_RUNTIME_HELPER=${ATRINIK_RUNTIME_HELPER}"
            "-DATRINIK_CLIENT_EXECUTABLE=$<TARGET_FILE:${EXECUTABLE}>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/verify_windows_client_sound.cmake"
        COMMENT "Verifying that the Windows client imports SDL3_mixer"
        VERBATIM)
endif ()

if (BUILD_TESTING)
    # Focused tests discard unrelated production handlers on each object format.
    if (APPLE)
        set(ATRINIK_TEST_DEAD_STRIP_OPTION "-Wl,-dead_strip")
    else ()
        set(ATRINIK_TEST_DEAD_STRIP_OPTION "-Wl,--gc-sections")
    endif ()
    set(ATRINIK_PYTHON3_EXECUTABLE "${Python3_EXECUTABLE}")

    # Headless dependency equivalence probe, also built independently by the
    # pinned Windows baseline producer (tools/ci/font-render-probe).
    add_executable(client-font-render-probe src/tests/font_render.c)
    atrinik_configure_target(client-font-render-probe)
    target_link_libraries(client-font-render-probe PRIVATE
        SDL3::SDL3 SDL3_ttf::SDL3_ttf)
    add_test(NAME client-font-output
        COMMAND "${ATRINIK_PYTHON3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/test_font_output.py"
            "$<TARGET_FILE:client-font-render-probe>")
    set_tests_properties(client-font-output PROPERTIES TIMEOUT 60)
    add_executable(client-font-output-cleanup-tests src/tests/font_output_cleanup.c)
    atrinik_configure_target(client-font-output-cleanup-tests)
    add_test(NAME client-font-output-cleanup
        COMMAND "${ATRINIK_PYTHON3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/test_font_output.py" --cleanup
            "$<TARGET_FILE:client-font-output-cleanup-tests>")
    set_tests_properties(client-font-output-cleanup PROPERTIES TIMEOUT 30)

    set(ATRINIK_GPU_FIXTURE_PROVENANCE_COMMAND
        "${ATRINIK_PYTHON3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/verify_gpu_fixture_provenance.py")
    if (ATRINIK_GPU_CONTENT_RUNTIME_DIR)
        list(APPEND ATRINIK_GPU_FIXTURE_PROVENANCE_COMMAND
            --content-runtime "${ATRINIK_GPU_CONTENT_RUNTIME_DIR}")
    endif ()
    add_test(NAME client-gpu-fixture-provenance
        COMMAND ${ATRINIK_GPU_FIXTURE_PROVENANCE_COMMAND})
    set_tests_properties(client-gpu-fixture-provenance PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        LABELS "gpu-conformance;fixture-provenance"
        TIMEOUT 30)

    add_test(
        NAME client-include-ownership
        COMMAND "${ATRINIK_PYTHON3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/test_client_include_ownership.py"
            "${CMAKE_CURRENT_SOURCE_DIR}")

    add_executable(client-audio-log-tests
        src/tests/audio_log.c
        src/client/audio_log.c)
    atrinik_configure_target(client-audio-log-tests)
    target_compile_definitions(client-audio-log-tests PRIVATE
        ATRINIK_TEST_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}")
    target_include_directories(client-audio-log-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-audio-log-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-audio-log COMMAND client-audio-log-tests)

    add_executable(client-sound-playback-tests
        src/tests/sound_playback.c
        src/client/audio_log.c
        src/client/sound_command.c
        src/client/sound.c)
    atrinik_configure_target(client-sound-playback-tests)
    target_compile_definitions(client-sound-playback-tests PRIVATE
        ATRINIK_SOUND_TESTING
        ATRINIK_TEST_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        HAVE_SDL_MIXER
        SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-sound-playback-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-sound-playback-tests PRIVATE
        Atrinik::Core
        SDL3::SDL3
        SDL3_mixer::SDL3_mixer)
    add_test(NAME client-sound-playback COMMAND client-sound-playback-tests)

    add_executable(client-user-data-tests
        src/tests/user_data.c
        src/client/user_data.c)
    atrinik_configure_target(client-user-data-tests)
    target_include_directories(client-user-data-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-user-data-tests PRIVATE Atrinik::Core)
    add_test(NAME client-user-data COMMAND client-user-data-tests)

    add_test(NAME client-lighting-lut-generated
        COMMAND "${ATRINIK_PYTHON3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_lighting_lut.py" --check)

    add_executable(client-lighting-transfer-tests
        src/tests/lighting_transfer.c
        src/client/lighting_transfer.c)
    atrinik_configure_target(client-lighting-transfer-tests)
    target_include_directories(client-lighting-transfer-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    add_test(NAME client-lighting-transfer COMMAND client-lighting-transfer-tests)

    add_executable(client-lighting-tests
        src/tests/client_lighting.c
        src/client/client_lighting.c)
    atrinik_configure_target(client-lighting-tests)
    target_include_directories(client-lighting-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-lighting-tests PRIVATE Atrinik::Core)
    add_test(NAME client-lighting COMMAND client-lighting-tests)

    add_executable(client-celestial-tests
        src/tests/client_celestial.c
        src/client/client_celestial.c)
    atrinik_configure_target(client-celestial-tests)
    target_include_directories(client-celestial-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-celestial-tests PRIVATE Atrinik::Core)
    add_test(NAME client-celestial COMMAND client-celestial-tests)

    add_executable(client-gpu-light-row-tests src/tests/gpu_light_row.c)
    atrinik_configure_target(client-gpu-light-row-tests)
    target_include_directories(client-gpu-light-row-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    add_test(NAME client-gpu-light-row COMMAND client-gpu-light-row-tests)

    add_executable(client-gpu-sprite-effect-abi-tests
        src/tests/gpu_sprite_effect_abi.c)
    atrinik_configure_target(client-gpu-sprite-effect-abi-tests)
    target_include_directories(client-gpu-sprite-effect-abi-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    add_test(NAME client-gpu-sprite-effect-abi
        COMMAND client-gpu-sprite-effect-abi-tests)
    add_test(NAME client-gpu-sprite-effect-abi-source
        COMMAND "${ATRINIK_PYTHON3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/validate_gpu_sprite_abi.py")

    add_executable(client-rich-presence-tests
        src/tests/rich_presence.c
        src/client/discord_rpc.c
        src/client/rich_presence_policy.c)
    atrinik_configure_target(client-rich-presence-tests)
    target_include_directories(client-rich-presence-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    if (MINGW)
        target_compile_definitions(client-rich-presence-tests PRIVATE DISCORD_RPC_TESTING)
        target_link_libraries(client-rich-presence-tests PRIVATE advapi32)
    endif ()
    add_test(NAME client-rich-presence COMMAND client-rich-presence-tests)
    set_tests_properties(client-rich-presence PROPERTIES TIMEOUT 10)

    add_executable(client-gpu-renderer-integration-tests
        src/tests/gpu_renderer_integration.c
        src/tests/gpu_light_row_profiler_stub.c
        src/client/gpu_renderer.c
        src/client/gpu_map_renderer.c
        src/client/lighting_transfer.c)
    add_dependencies(client-gpu-renderer-integration-tests atrinik-gpu-shaders)
    atrinik_configure_target(client-gpu-renderer-integration-tests)
    target_compile_definitions(client-gpu-renderer-integration-tests PRIVATE
        ATRINIK_GPU_CONFORMANCE_TESTS
        ATRINIK_GPU_LIGHT_ROW_ORACLE
        "ATRINIK_GPU_SHADER_COHORT=\"${ATRINIK_GPU_SHADER_COHORT}\""
        SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-gpu-renderer-integration-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-gpu-renderer-integration-tests PRIVATE
        Atrinik::Core
        OpenSSL::Crypto
        SDL3::SDL3)
    if (WIN32)
        target_link_libraries(client-gpu-renderer-integration-tests PRIVATE
            d3d12
            dxgi
            dxguid
            gdi32)
    endif ()
    add_test(NAME client-gpu-renderer-integration
        COMMAND client-gpu-renderer-integration-tests)
    if (ATRINIK_GPU_CONFORMANCE_REQUIRED)
        set_tests_properties(client-gpu-renderer-integration PROPERTIES
            ENVIRONMENT "ATRINIK_GPU_CONFORMANCE_REQUIRED=1"
            LABELS gpu-conformance)
    else ()
        set_tests_properties(client-gpu-renderer-integration PROPERTIES
            LABELS gpu-conformance
            SKIP_RETURN_CODE 77)
    endif ()

    # The production GPU replay and its semantic assertions are portable and
    # must compile on every supported backend, including MinGW/D3D12 runners.
    target_compile_definitions(${EXECUTABLE} PRIVATE
        ATRINIK_GPU_CONFORMANCE_TESTS
        ATRINIK_WIDGET_TESTS)

    add_test(NAME client-help-parser COMMAND ${EXECUTABLE} --help-parser-test)
    add_test(NAME client-text-glyph-cache
        COMMAND ${EXECUTABLE} --text-glyph-cache-test
            ${CMAKE_CURRENT_SOURCE_DIR}/fonts/sans.ttf)

    add_test(NAME client-access-lifecycle COMMAND ${EXECUTABLE} --access-lifecycle-test)
    add_test(NAME client-book-edit-lifecycle COMMAND ${EXECUTABLE} --book-edit-lifecycle-test)

    add_executable(client-capture-privacy-tests
        src/tests/capture_privacy.c src/client/capture_privacy.c)
    atrinik_configure_target(client-capture-privacy-tests)
    target_include_directories(client-capture-privacy-tests PRIVATE src/include)
    add_test(NAME client-capture-privacy COMMAND client-capture-privacy-tests)

    add_test(NAME client-cli-options
        COMMAND ${EXECUTABLE}
            --connect=example:account:password:character
            --connect=second:account::
            --game_news_url=https://news.example/
            --game_news_url=off
            --help)
    add_test(NAME client-cli-connect-password-file-error
        COMMAND ${EXECUTABLE}
            --connect_password_file=${CMAKE_CURRENT_SOURCE_DIR}/src/tests/fixtures/missing-password
            --help=connect_password_file)

    if (NOT MINGW)
        target_compile_definitions(${EXECUTABLE} PRIVATE ATRINIK_SOUND_TESTS)

        add_test(NAME client-sound
            COMMAND atrinik --sound-test
                "${CMAKE_CURRENT_SOURCE_DIR}/src/tests/fixtures/audio")
        set_tests_properties(client-sound PROPERTIES
            ENVIRONMENT "SDL_AUDIO_DRIVER=dummy"
            TIMEOUT 30)

        add_test(NAME client-sound-fixture
            COMMAND ${CMAKE_COMMAND}
                -DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/src/tests/fixtures/audio/opus-tone.mid
                -DCHECKSUM_FILE=${CMAKE_CURRENT_SOURCE_DIR}/src/tests/fixtures/audio/opus-tone.sha256
                -P ${CMAKE_CURRENT_SOURCE_DIR}/src/tests/fixtures/audio/verify.cmake)

    add_executable(client-stun-config-tests
        src/tests/stun_config.c
        src/client/stun_config.c)
    atrinik_configure_target(client-stun-config-tests)
    target_include_directories(client-stun-config-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-stun-config-tests PRIVATE Atrinik::Core)
    add_test(NAME client-stun-config COMMAND client-stun-config-tests)

    add_executable(client-setting-value-tests
        src/tests/setting_value.c
        src/client/setting_value.c)
    atrinik_configure_target(client-setting-value-tests)
    target_include_directories(client-setting-value-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-setting-value-tests PRIVATE Atrinik::Core)
    add_test(NAME client-setting-value COMMAND client-setting-value-tests)

    add_executable(client-sound-command-tests
        src/tests/sound_command.c
        src/client/sound_command.c)
    atrinik_configure_target(client-sound-command-tests)
    target_compile_definitions(client-sound-command-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-sound-command-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-sound-command-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-sound-command COMMAND client-sound-command-tests)

    add_executable(client-metaserver-options-tests
        src/tests/metaserver_options.c
        src/client/metaserver_options.c)
    atrinik_configure_target(client-metaserver-options-tests)
    target_include_directories(client-metaserver-options-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-metaserver-options-tests PRIVATE Atrinik::Core)
    add_test(NAME client-metaserver-options COMMAND client-metaserver-options-tests)

    add_executable(client-metaserver-lifecycle-tests
        src/tests/metaserver_lifecycle.c
        src/client/access_attempt.c
        src/client/access_resolver.c
        src/client/metaserver.c
        src/client/metaserver_options.c)
    atrinik_configure_target(client-metaserver-lifecycle-tests)
    target_compile_definitions(client-metaserver-lifecycle-tests PRIVATE
        CLIENT_METASERVER_TESTING
        SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-metaserver-lifecycle-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-metaserver-lifecycle-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-metaserver-lifecycle COMMAND client-metaserver-lifecycle-tests)
    set_tests_properties(client-metaserver-lifecycle PROPERTIES TIMEOUT 10)

    add_executable(client-access-tests
        src/tests/access.c
        src/client/access_admin_response.c
        src/client/access_attempt.c
        src/client/access_protocol.c)
    atrinik_configure_target(client-access-tests)
    target_include_directories(client-access-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-access-tests PRIVATE Atrinik::Core)
    add_test(NAME client-access COMMAND client-access-tests)

    add_executable(client-access-admin-tests
        src/tests/access_admin.c
        src/client/access_admin.c
        src/client/access_admin_response.c)
    atrinik_configure_target(client-access-admin-tests)
    target_include_directories(client-access-admin-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-access-admin-tests PRIVATE
        Atrinik::Core SDL3::SDL3 OpenSSL::Crypto)
    add_test(NAME client-access-admin COMMAND client-access-admin-tests)

    add_executable(client-access-resolver-tests
        src/tests/access_resolver.c
        src/client/metaserver_direct.c
        src/client/metaserver_directory.c
        src/client/access_resolver.c
        src/client/access_attempt.c
        src/client/metaserver_options.c)
    atrinik_configure_target(client-access-resolver-tests)
    target_include_directories(client-access-resolver-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-access-resolver-tests PRIVATE Atrinik::Core SDL3::SDL3)
    if (TARGET LibXml2::LibXml2)
        target_link_libraries(client-access-resolver-tests PRIVATE LibXml2::LibXml2)
    else ()
        target_include_directories(client-access-resolver-tests PRIVATE ${LIBXML2_INCLUDE_DIR})
        target_link_libraries(client-access-resolver-tests PRIVATE ${LIBXML2_LIBRARIES})
    endif ()
    add_test(NAME client-access-resolver COMMAND client-access-resolver-tests)

    add_executable(client-window-title-tests
        src/tests/window_title.c
        src/client/window_title.c)
    atrinik_configure_target(client-window-title-tests)
    target_include_directories(client-window-title-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-window-title-tests PRIVATE SDL3::SDL3)
    add_test(NAME client-window-title COMMAND client-window-title-tests)

    add_executable(client-metaserver-directory-tests
        src/tests/metaserver_directory.c
        src/client/metaserver_directory.c)
    atrinik_configure_target(client-metaserver-directory-tests)
    target_include_directories(client-metaserver-directory-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-metaserver-directory-tests PRIVATE Atrinik::Core)
    if (TARGET LibXml2::LibXml2)
        target_link_libraries(client-metaserver-directory-tests PRIVATE LibXml2::LibXml2)
    else ()
        target_include_directories(client-metaserver-directory-tests PRIVATE ${LIBXML2_INCLUDE_DIR})
        target_link_libraries(client-metaserver-directory-tests PRIVATE ${LIBXML2_LIBRARIES})
    endif ()
    add_test(NAME client-metaserver-directory
        COMMAND client-metaserver-directory-tests
            "${CMAKE_CURRENT_SOURCE_DIR}/src/tests/fixtures/classic-directory-v6.xml")

    add_executable(client-connection-failure-tests
        src/tests/connection_failure.c
        src/client/connection_failure.c
        src/client/metaserver_identity.c)
    atrinik_configure_target(client-connection-failure-tests)
    target_include_directories(client-connection-failure-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-connection-failure-tests PRIVATE Atrinik::Core)
    add_test(NAME client-connection-failure COMMAND client-connection-failure-tests)

    add_executable(client-packet-payload-tests
        src/tests/packet_payload.c
        src/client/packet_payload.c)
    atrinik_configure_target(client-packet-payload-tests)
    target_include_directories(client-packet-payload-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-packet-payload-tests PRIVATE Atrinik::Core)
    add_test(NAME client-packet-payload COMMAND client-packet-payload-tests)

    add_executable(client-keepalive-tests
        src/tests/keepalive.c
        src/client/keepalive.c)
    atrinik_configure_target(client-keepalive-tests)
    target_include_directories(client-keepalive-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-keepalive-tests PRIVATE Atrinik::Core)
    add_test(NAME client-keepalive COMMAND client-keepalive-tests)

    add_executable(client-network-graph-tests
        src/tests/network_graph.c
        src/client/keepalive.c
        src/client/network_graph_data.c)
    atrinik_configure_target(client-network-graph-tests)
    target_include_directories(client-network-graph-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-network-graph-tests PRIVATE Atrinik::Core)
    add_test(NAME client-network-graph COMMAND client-network-graph-tests)

    add_executable(client-command-queue-tests
        src/tests/client_command_queue.c
        src/client/client_command_queue.c)
    atrinik_configure_target(client-command-queue-tests)
    target_compile_definitions(client-command-queue-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-command-queue-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-command-queue-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-command-queue COMMAND client-command-queue-tests)

    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(client-socket-output-tests
            src/tests/socket_output.c
            src/client/client_command_queue.c)
        atrinik_configure_target(client-socket-output-tests)
        target_compile_definitions(client-socket-output-tests PRIVATE SDL_DISABLE_OLD_NAMES)
        target_include_directories(client-socket-output-tests BEFORE PRIVATE
            ${CMAKE_CURRENT_BINARY_DIR}/src/include
            ${CMAKE_CURRENT_SOURCE_DIR}/src/include
            ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
            ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_compile_options(client-socket-output-tests PRIVATE
            -ffunction-sections -fdata-sections)
        target_link_options(client-socket-output-tests PRIVATE -Wl,--gc-sections)
        target_link_libraries(client-socket-output-tests PRIVATE Atrinik::Core SDL3::SDL3)
        add_test(NAME client-socket-output COMMAND client-socket-output-tests)
    endif ()

    add_executable(client-keybind-input-tests
        src/tests/keybind_input.c
        src/client/keybind_event.c
        src/client/keybind_input.c
        src/client/keybind_storage.c)
    atrinik_configure_target(client-keybind-input-tests)
    target_compile_definitions(client-keybind-input-tests PRIVATE
        ATRINIK_TEST_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
        ATRINIK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-keybind-input-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-keybind-input-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-keybind-input COMMAND client-keybind-input-tests)

    add_executable(client-move-stream-tests
        src/tests/move_stream.c
        src/client/keybind_input.c
        src/events/move.c)
    atrinik_configure_target(client-move-stream-tests)
    target_compile_definitions(client-move-stream-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-move-stream-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-move-stream-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-move-stream COMMAND client-move-stream-tests)

    add_executable(client-region-exploration-tests
        src/tests/region_exploration.c src/client/region_exploration.c)
    atrinik_configure_target(client-region-exploration-tests)
    target_include_directories(client-region-exploration-tests PRIVATE src/include)
    target_link_libraries(client-region-exploration-tests PRIVATE Atrinik::Core OpenSSL::Crypto)
    add_test(NAME client-region-exploration COMMAND client-region-exploration-tests
        "${CMAKE_CURRENT_BINARY_DIR}/region-exploration-cache-test")

    add_executable(client-live-movement-route-tests
        src/tests/live_movement_route.c src/client/live_movement_route.c)
    atrinik_configure_target(client-live-movement-route-tests)
    target_include_directories(client-live-movement-route-tests PRIVATE src/include)
    target_link_libraries(client-live-movement-route-tests PRIVATE Atrinik::Core OpenSSL::Crypto)
    if (TARGET LibXml2::LibXml2)
        target_link_libraries(client-live-movement-route-tests PRIVATE LibXml2::LibXml2)
    else ()
        target_include_directories(client-live-movement-route-tests PRIVATE ${LIBXML2_INCLUDE_DIR})
        target_link_libraries(client-live-movement-route-tests PRIVATE ${LIBXML2_LIBRARIES})
    endif ()
    add_test(NAME client-live-movement-route COMMAND client-live-movement-route-tests)
    add_test(NAME client-live-movement-report
        COMMAND "${ATRINIK_PYTHON3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/test_verify_live_movement.py")

    add_executable(client-live-movement-input-tests src/tests/live_movement_input.c)
    atrinik_configure_target(client-live-movement-input-tests)
    target_include_directories(client-live-movement-input-tests PRIVATE src/include)
    target_link_libraries(client-live-movement-input-tests PRIVATE SDL3::SDL3)
    add_test(NAME client-live-movement-input COMMAND client-live-movement-input-tests)

    add_executable(client-window-pace-tests src/tests/window_pace.c)
    atrinik_configure_target(client-window-pace-tests)
    target_include_directories(client-window-pace-tests PRIVATE src/include)
    target_link_libraries(client-window-pace-tests PRIVATE SDL3::SDL3)
    add_test(NAME client-window-pace COMMAND client-window-pace-tests)

    add_executable(client-live-movement-tests
        src/tests/live_movement.c src/client/live_movement_route.c)
    atrinik_configure_target(client-live-movement-tests)
    target_include_directories(client-live-movement-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-live-movement-tests PRIVATE
        Atrinik::Core SDL3::SDL3 OpenSSL::Crypto)
    if (TARGET LibXml2::LibXml2)
        target_link_libraries(client-live-movement-tests PRIVATE LibXml2::LibXml2)
    else ()
        target_include_directories(client-live-movement-tests PRIVATE ${LIBXML2_INCLUDE_DIR})
        target_link_libraries(client-live-movement-tests PRIVATE ${LIBXML2_LIBRARIES})
    endif ()
    add_test(NAME client-live-movement COMMAND client-live-movement-tests)

    add_executable(client-live-movement-capture-tests
        src/tests/live_movement_capture.c src/client/live_movement_capture.c
        src/client/capture_privacy.c)
    atrinik_configure_target(client-live-movement-capture-tests)
    target_compile_definitions(client-live-movement-capture-tests PRIVATE
        ATRINIK_LIVE_MOVEMENT_CAPTURE_TESTING)
    target_include_directories(client-live-movement-capture-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-live-movement-capture-tests PRIVATE
        Atrinik::Core SDL3::SDL3 OpenSSL::Crypto)
    add_test(NAME client-live-movement-capture COMMAND client-live-movement-capture-tests)

    add_executable(client-video-avi-tests
        src/tests/video_avi.c src/client/video_avi.c)
    atrinik_configure_target(client-video-avi-tests)
    target_include_directories(client-video-avi-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    add_test(NAME client-video-avi
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/test_video_avi.py"
            "$<TARGET_FILE:client-video-avi-tests>")

    if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(client-video-recording-tests
            src/tests/video_recording.c src/client/video_recording.c src/client/capture_privacy.c)
        atrinik_configure_target(client-video-recording-tests)
        target_include_directories(client-video-recording-tests BEFORE PRIVATE
            ${CMAKE_CURRENT_BINARY_DIR}/src/include
            ${CMAKE_CURRENT_SOURCE_DIR}/src/include
            ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
            ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_link_libraries(client-video-recording-tests PRIVATE Atrinik::Core SDL3::SDL3)
        add_test(NAME client-video-recording COMMAND client-video-recording-tests)
        add_test(NAME client-video-encoder
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/tests/test_video_encoder.py"
                "$<TARGET_FILE:${EXECUTABLE}>")
        add_executable(client-video-encoder-failure-tests
            src/tests/video_encoder_failure.c src/client/video_encoder.c src/client/video_avi.c)
        atrinik_configure_target(client-video-encoder-failure-tests)
        target_include_directories(client-video-encoder-failure-tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
        target_link_libraries(client-video-encoder-failure-tests PRIVATE
            SDL3::SDL3 SDL3_image::SDL3_image)
        add_test(NAME client-video-encoder-failure COMMAND client-video-encoder-failure-tests)
        set_tests_properties(client-video-recording client-video-encoder
            client-video-encoder-failure PROPERTIES TIMEOUT 60)
    endif ()

    add_executable(client-compound-packet-tests
        src/tests/compound_packet.c
        src/client/book_edit_packet.c
        src/client/commands.c
        src/client/item_packet.c
        src/gui/popups/interface_packet.c)
    atrinik_configure_target(client-compound-packet-tests)
    # Keep optimized switch tables separate when discarding unrelated handlers.
    target_compile_options(client-compound-packet-tests PRIVATE
        $<$<COMPILE_LANG_AND_ID:C,Clang>:-ffunction-sections>
        $<$<COMPILE_LANG_AND_ID:C,Clang>:-fdata-sections>)
    target_link_options(client-compound-packet-tests PRIVATE
        $<$<LINK_LANG_AND_ID:C,Clang>:${ATRINIK_TEST_DEAD_STRIP_OPTION}>)
    target_compile_definitions(client-compound-packet-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-compound-packet-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-compound-packet-tests PRIVATE
        Atrinik::Core
        SDL3::SDL3
        SDL3_image::SDL3_image
        SDL3_ttf::SDL3_ttf)
    add_test(NAME client-compound-packet COMMAND client-compound-packet-tests)

    add_executable(client-book-edit-tests
        src/tests/book_edit.c src/client/book_edit_packet.c src/client/book_edit_model.c src/gui/toolkit/text_input.c)
    atrinik_configure_target(client-book-edit-tests)
    target_compile_options(client-book-edit-tests PRIVATE
        $<$<COMPILE_LANG_AND_ID:C,Clang>:-ffunction-sections>
        $<$<COMPILE_LANG_AND_ID:C,Clang>:-fdata-sections>)
    target_link_options(client-book-edit-tests PRIVATE
        $<$<LINK_LANG_AND_ID:C,Clang>:${ATRINIK_TEST_DEAD_STRIP_OPTION}>)
    target_compile_definitions(client-book-edit-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-book-edit-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-book-edit-tests PRIVATE Atrinik::Core SDL3::SDL3 SDL3_ttf::SDL3_ttf)
    add_test(NAME client-book-edit COMMAND client-book-edit-tests)

    add_executable(client-player-status-tests
        src/tests/player_status.c
        src/client/player_status.c
        src/gui/widgets/active_effects_model.c)
    atrinik_configure_target(client-player-status-tests)
    target_compile_definitions(client-player-status-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-player-status-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-player-status-tests PRIVATE
        Atrinik::Core
        SDL3::SDL3)
    add_test(NAME client-player-status COMMAND client-player-status-tests)

    add_executable(client-face-asset-tests
        src/tests/face_asset.c
        src/client/face_asset.c)
    atrinik_configure_target(client-face-asset-tests)
    target_include_directories(client-face-asset-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    target_link_libraries(client-face-asset-tests PRIVATE Atrinik::Core)
    add_test(NAME client-face-asset COMMAND client-face-asset-tests)

    add_executable(client-face-cache-tests
        src/tests/face_cache.c
        src/client/face_cache.c)
    atrinik_configure_target(client-face-cache-tests)
    target_compile_definitions(client-face-cache-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-face-cache-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-face-cache-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-face-cache COMMAND client-face-cache-tests)

    add_executable(client-face-request-tests
        src/tests/face_request.c
        src/client/image.c
        src/client/face_asset.c
        src/client/face_loader.c
        src/client/image_codec.c)
    atrinik_configure_target(client-face-request-tests)
    target_compile_definitions(client-face-request-tests PRIVATE
        ATRINIK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        ATRINIK_FACE_REQUEST_TESTING
        ATRINIK_IMAGE_CODEC_TESTING
        FACE_URGENT_MAX_AGE_MS=5
        FACE_TRANSFER_RETRY_BASE_MS=1
        SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-face-request-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-face-request-tests PRIVATE
        Atrinik::Core
        SDL3::SDL3
        SDL3_image::SDL3_image)
    add_test(NAME client-face-request COMMAND client-face-request-tests)

    add_executable(client-image-codec-tests
        src/tests/image_codec.c
        src/client/image_codec.c)
    atrinik_configure_target(client-image-codec-tests)
    target_compile_definitions(client-image-codec-tests PRIVATE
        ATRINIK_IMAGE_CODEC_TESTING
        SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-image-codec-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-image-codec-tests PRIVATE
        Atrinik::Core
        SDL3::SDL3
        SDL3_image::SDL3_image)
    add_test(NAME client-image-codec COMMAND client-image-codec-tests)
    set_tests_properties(client-image-codec PROPERTIES TIMEOUT 10)

    add_executable(client-face-stream-tests
        src/tests/face_stream.c
        src/client/asset.c)
    atrinik_configure_target(client-face-stream-tests)
    target_compile_definitions(client-face-stream-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-face-stream-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-face-stream-tests PRIVATE
        Atrinik::Core
        SDL3::SDL3)
    add_test(NAME client-face-stream COMMAND client-face-stream-tests)
    set_tests_properties(client-face-stream PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 20)

    add_executable(client-asset-batch-tests
        src/tests/asset_batch.c
        src/client/asset.c)
    atrinik_configure_target(client-asset-batch-tests)
    target_compile_definitions(client-asset-batch-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-asset-batch-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-asset-batch-tests PRIVATE
        Atrinik::Core
        SDL3::SDL3)
    add_test(NAME client-asset-batch COMMAND client-asset-batch-tests)
    set_tests_properties(client-asset-batch PROPERTIES TIMEOUT 10)

    add_executable(client-surface-primitives-tests
        src/tests/surface_primitives.c
        src/client/sprite_pixels.c
        src/gui/toolkit/surface_primitives.c)
    atrinik_configure_target(client-surface-primitives-tests)
    target_compile_definitions(client-surface-primitives-tests PRIVATE
        ATRINIK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-surface-primitives-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-surface-primitives-tests PRIVATE
        Atrinik::Core
        SDL3::SDL3
        SDL3_image::SDL3_image)
    add_test(NAME client-surface-primitives COMMAND client-surface-primitives-tests)

    add_executable(client-text-color-tests
        src/tests/text_color.c
        src/gui/toolkit/text_color.c)
    atrinik_configure_target(client-text-color-tests)
    target_compile_definitions(client-text-color-tests PRIVATE
        ATRINIK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-text-color-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-text-color-tests PRIVATE
        Atrinik::Core
        SDL3::SDL3
        SDL3_ttf::SDL3_ttf)
    add_test(NAME client-text-color COMMAND client-text-color-tests)

    add_executable(client-textwin-event-tests
        src/tests/textwin_event.c
        src/gui/widgets/textwin_event.c)
    atrinik_configure_target(client-textwin-event-tests)
    target_compile_definitions(client-textwin-event-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-textwin-event-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-textwin-event-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-textwin-event COMMAND client-textwin-event-tests)

    add_executable(client-list-event-tests
        src/tests/list_event.c
        src/client/keybind.c
        src/client/keybind_event.c
        src/client/keybind_input.c
        src/client/keybind_storage.c
        src/gui/toolkit/text_input.c)
    atrinik_configure_target(client-list-event-tests)
    target_compile_definitions(client-list-event-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_compile_options(client-list-event-tests PRIVATE
        $<$<COMPILE_LANG_AND_ID:C,Clang>:-ffunction-sections>)
    target_link_options(client-list-event-tests PRIVATE
        $<$<LINK_LANG_AND_ID:C,Clang>:${ATRINIK_TEST_DEAD_STRIP_OPTION}>)
    target_include_directories(client-list-event-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-list-event-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-list-event COMMAND client-list-event-tests)

    add_executable(client-item-drag-tests src/tests/item_drag.c)
    atrinik_configure_target(client-item-drag-tests)
    target_compile_definitions(client-item-drag-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_compile_options(client-item-drag-tests PRIVATE
        $<$<COMPILE_LANG_AND_ID:C,Clang>:-ffunction-sections>)
    target_link_options(client-item-drag-tests PRIVATE
        $<$<LINK_LANG_AND_ID:C,Clang>:${ATRINIK_TEST_DEAD_STRIP_OPTION}>)
    target_include_directories(client-item-drag-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-item-drag-tests PRIVATE
        Atrinik::Core SDL3::SDL3)
    add_test(NAME client-item-drag COMMAND client-item-drag-tests)

    add_executable(client-notification-tests src/tests/notification.c)
    atrinik_configure_target(client-notification-tests)
    target_compile_definitions(client-notification-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_compile_options(client-notification-tests PRIVATE
        $<$<COMPILE_LANG_AND_ID:C,Clang>:-ffunction-sections>)
    target_link_options(client-notification-tests PRIVATE
        $<$<LINK_LANG_AND_ID:C,Clang>:${ATRINIK_TEST_DEAD_STRIP_OPTION}>)
    target_include_directories(client-notification-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-notification-tests PRIVATE
        Atrinik::Core SDL3::SDL3 SDL3_ttf::SDL3_ttf)
    add_test(NAME client-notification COMMAND client-notification-tests)

    add_executable(client-widget-priority-tests
        src/tests/widget_priority.c
        src/gui/toolkit/widget_priority.c)
    atrinik_configure_target(client-widget-priority-tests)
    target_compile_definitions(client-widget-priority-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-widget-priority-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-widget-priority-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-widget-priority COMMAND client-widget-priority-tests)

    add_executable(client-render-profiler-tests
        src/tests/render_profiler.c
        src/gui/widgets/render_profiler.c)
    atrinik_configure_target(client-render-profiler-tests)
    target_compile_definitions(client-render-profiler-tests PRIVATE
        ATRINIK_RENDER_PROFILER_TESTING
        SDL_DISABLE_OLD_NAMES)
    target_compile_options(client-render-profiler-tests PRIVATE
        $<$<COMPILE_LANG_AND_ID:C,Clang>:-ffunction-sections>)
    target_link_options(client-render-profiler-tests PRIVATE
        $<$<LINK_LANG_AND_ID:C,Clang>:${ATRINIK_TEST_DEAD_STRIP_OPTION}>)
    target_include_directories(client-render-profiler-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-render-profiler-tests PRIVATE
        Atrinik::Core
        SDL3::SDL3
        SDL3_ttf::SDL3_ttf)
    add_test(NAME client-render-profiler COMMAND client-render-profiler-tests)

    add_executable(client-gpu-renderer-tests
        src/tests/gpu_renderer.c
        src/client/gpu_renderer.c)
    atrinik_configure_target(client-gpu-renderer-tests)
    target_compile_definitions(client-gpu-renderer-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-gpu-renderer-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-gpu-renderer-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-gpu-renderer COMMAND client-gpu-renderer-tests)

    add_executable(client-map-light-state-tests src/tests/map_light_state.c)
    atrinik_configure_target(client-map-light-state-tests)
    target_compile_definitions(client-map-light-state-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-map-light-state-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-map-light-state-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-map-light-state COMMAND client-map-light-state-tests)

    add_executable(client-map-visibility-tests
        src/tests/map_visibility.c
        src/client/lighting_transfer.c
        src/client/map_visibility.c)
    atrinik_configure_target(client-map-visibility-tests)
    target_compile_definitions(client-map-visibility-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-map-visibility-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-map-visibility-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-map-visibility COMMAND client-map-visibility-tests)

    add_executable(client-map-transform-tests
        src/tests/map_transform.c
        src/client/map_transform.c)
    atrinik_configure_target(client-map-transform-tests)
    target_include_directories(client-map-transform-tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include)
    add_test(NAME client-map-transform COMMAND client-map-transform-tests)

    add_executable(client-playerdoll-equipment-tests
        src/tests/playerdoll_equipment.c
        src/gui/widgets/playerdoll_equipment.c)
    atrinik_configure_target(client-playerdoll-equipment-tests)
    target_compile_definitions(client-playerdoll-equipment-tests PRIVATE SDL_DISABLE_OLD_NAMES)
    target_include_directories(client-playerdoll-equipment-tests BEFORE PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/toolkit/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(client-playerdoll-equipment-tests PRIVATE Atrinik::Core SDL3::SDL3)
    add_test(NAME client-playerdoll-equipment COMMAND client-playerdoll-equipment-tests)

    add_test(NAME client-widget-priority-integration
        COMMAND atrinik --widget-priority-test
            "${CMAKE_CURRENT_SOURCE_DIR}/src/tests/fixtures/widget-priority-interface.cfg"
            "${CMAKE_CURRENT_BINARY_DIR}/widget-priority-interface-saved.cfg")
    set_tests_properties(client-widget-priority-integration PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(NAME client-region-exploration-integration COMMAND atrinik --region-exploration-test)
    add_test(NAME client-map-state-integration COMMAND atrinik --map-state-test)
    add_test(NAME client-command-log COMMAND atrinik --command-log-test
        "${CMAKE_CURRENT_SOURCE_DIR}/data/settings.txt")

    endif ()

    set(gpu_player_view_fixtures
        smooth
        radial-light-smooth
        exit-cues
        living-outline-translucent
        living-outline-retained-fow
        remembered-floor-smooth
        remembered-floor-discrete
        map-overlay-linked-depth
        map-overlay-widget-state
        map-overlay-elevated
        visibility-fade-centered
        presentation-day
        presentation-dusk
        presentation-night
        presentation-saturated
        edge-lighting
        ground-coverage
        floor-composition
        soft-clear-fade
        brynknot-movement
        gpu-qualification-town-25x25
        gpu-ui-closure)
    foreach (fixture IN LISTS gpu_player_view_fixtures)
        add_test(NAME client-gpu-player-view-${fixture}
            COMMAND atrinik --gpu-player-view
                "${CMAKE_CURRENT_SOURCE_DIR}/src/tests/fixtures/player_view/${fixture}.xml")
        set_tests_properties(client-gpu-player-view-${fixture} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            ENVIRONMENT "SDL_VIDEODRIVER=offscreen"
            LABELS "gpu-conformance;production-fixture"
            SKIP_RETURN_CODE 77
            DEPENDS client-gpu-fixture-provenance
            TIMEOUT 60)
    endforeach ()
endif ()

# Installer.
if (PACKAGE_TYPE STREQUAL "deb")
    # Debian payload directories must remain traversable with a restrictive
    # build umask; these permissions also cover install-created ancestors.
    set(CMAKE_INSTALL_DEFAULT_DIRECTORY_PERMISSIONS
        OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
        WORLD_READ WORLD_EXECUTE)
    # CPack and install rules may create intermediate ancestors before applying
    # default permissions to their final destination. Normalize only the owned
    # package layout, including /usr, for standalone cpack invocations too.
    foreach (directory IN ITEMS "." games share share/applications share/pixmaps
            share/doc share/doc/atrinik share/doc/atrinik/licenses
            share/doc/atrinik/licenses/llvm share/games share/games/atrinik)
        install(DIRECTORY DESTINATION "${directory}" COMPONENT AtrinikClient
            DIRECTORY_PERMISSIONS ${CMAKE_INSTALL_DEFAULT_DIRECTORY_PERMISSIONS})
    endforeach ()
endif ()
if (WIN32 AND NOT UNIX)
    set(INSTALL_SUBDIR_BIN ".")
    set(INSTALL_SUBDIR_SHARE ".")
    set(INSTALL_SUBDIR_DOC ".")

    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/InstallWindowsRuntime.cmake")
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/InstallWindowsRuntime.cmake")
    else ()
        include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/InstallWindowsRuntime.cmake")
    endif ()

    set(ATRINIK_WINDOWS_RUNTIME_DIR "" CACHE PATH
        "Directory containing LLVM-MinGW runtime DLLs for portable packages")
    set(ATRINIK_CA_BUNDLE "${CMAKE_CURRENT_SOURCE_DIR}/ca-bundle.crt" CACHE FILEPATH
        "CA certificate bundle to install with the client")

    install(TARGETS atrinik
        RUNTIME DESTINATION ${INSTALL_SUBDIR_BIN})

    if (ATRINIK_WINDOWS_RUNTIME_DIR)
        file(GLOB ATRINIK_WINDOWS_RUNTIME_DLLS
            "${ATRINIK_WINDOWS_RUNTIME_DIR}/*.dll")

        if (ATRINIK_WINDOWS_RUNTIME_DLLS)
            atrinik_install_windows_runtime("${INSTALL_SUBDIR_BIN}"
                "$<TARGET_FILE:atrinik>")

            # A c-ares runtime must carry the complete notice from its toolchain.
            set(ATRINIK_WINDOWS_CARES_LICENSE
                "${ATRINIK_WINDOWS_RUNTIME_DIR}/../share/licenses/c-ares/LICENSE.md"
                CACHE FILEPATH "c-ares license accompanying the Windows runtime DLL")
            foreach (runtime_dll IN LISTS ATRINIK_WINDOWS_RUNTIME_DLLS)
                get_filename_component(runtime_name "${runtime_dll}" NAME)
                string(TOLOWER "${runtime_name}" runtime_name)
                if (runtime_name MATCHES "^(lib)?cares[^/]*\\.dll$")
                    if (NOT EXISTS "${ATRINIK_WINDOWS_CARES_LICENSE}" OR
                            IS_DIRECTORY "${ATRINIK_WINDOWS_CARES_LICENSE}")
                        message(FATAL_ERROR
                            "c-ares runtime requires ATRINIK_WINDOWS_CARES_LICENSE: "
                            "${ATRINIK_WINDOWS_CARES_LICENSE}")
                    endif ()
                    install(FILES "${ATRINIK_WINDOWS_CARES_LICENSE}"
                        DESTINATION ${INSTALL_SUBDIR_BIN} RENAME c-ares-LICENSE.md)
                    break()
                endif ()
            endforeach ()
        else ()
            message(FATAL_ERROR
                "No DLLs found in ATRINIK_WINDOWS_RUNTIME_DIR: ${ATRINIK_WINDOWS_RUNTIME_DIR}")
        endif ()
    elseif (PACKAGE_TYPE STREQUAL "zip")
        message(WARNING "ATRINIK_WINDOWS_RUNTIME_DIR is empty; portable packages will not include dependency DLLs")
    endif ()

    install(FILES "${ATRINIK_CA_BUNDLE}" DESTINATION ${INSTALL_SUBDIR_BIN}
        RENAME ca-bundle.crt)

    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/timidity.cfg")
        install(FILES timidity.cfg DESTINATION ${INSTALL_SUBDIR_BIN})
    endif ()
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/timidity")
        install(DIRECTORY timidity DESTINATION ${INSTALL_SUBDIR_BIN})
    endif ()
else ()
    if (PACKAGE_TYPE STREQUAL "appimage")
        set(INSTALL_SUBDIR_BIN "bin")
    else ()
        set(INSTALL_SUBDIR_BIN "games")
    endif ()
    set(INSTALL_SUBDIR_SHARE "share/games/atrinik")
    set(INSTALL_SUBDIR_DOC "share/doc/atrinik")
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/InstallLLVMRuntime.cmake")
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/InstallLLVMRuntime.cmake")
    else ()
        include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/InstallLLVMRuntime.cmake")
    endif ()
    atrinik_install_llvm_runtime_notices("${INSTALL_SUBDIR_DOC}" AtrinikClient)

    set(ATRINIK_DESKTOP_FILE "${CMAKE_CURRENT_SOURCE_DIR}/atrinik.desktop")
    if (PACKAGE_TYPE STREQUAL "deb")
        file(READ "${ATRINIK_DESKTOP_FILE}" desktop_entry)
        string(REPLACE "Exec=atrinik\n" "Exec=/usr/games/atrinik\n"
            desktop_entry "${desktop_entry}")
        set(ATRINIK_DESKTOP_FILE "${CMAKE_CURRENT_BINARY_DIR}/atrinik.desktop")
        file(WRITE "${ATRINIK_DESKTOP_FILE}" "${desktop_entry}")
    endif ()
    install(FILES "${ATRINIK_DESKTOP_FILE}"
        DESTINATION "share/applications" COMPONENT AtrinikClient)
    install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/textures/icon.png
        DESTINATION "share/pixmaps" RENAME "atrinik.png" COMPONENT AtrinikClient)
endif ()

if (NOT WIN32 OR UNIX)
    install(TARGETS atrinik DESTINATION ${INSTALL_SUBDIR_BIN}
        COMPONENT AtrinikClient)
endif ()
install(FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/INSTALL
        ${CMAKE_CURRENT_SOURCE_DIR}/README.md
        ${ATRINIK_LICENSE_FILE}
        ${ATRINIK_ATTRIBUTIONS_FILE}
        ${CMAKE_CURRENT_SOURCE_DIR}/client.cfg
        DESTINATION ${INSTALL_SUBDIR_DOC} COMPONENT AtrinikClient)
install(DIRECTORY
        textures cache data fonts gfx_user settings sound srv_files
        DESTINATION ${INSTALL_SUBDIR_SHARE} COMPONENT AtrinikClient
        PATTERN ".git" EXCLUDE
        PATTERN "discord-application-id" EXCLUDE)
if (PACKAGE_TYPE STREQUAL "deb" OR PACKAGE_TYPE STREQUAL "appimage")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/client.cfg"
        DESTINATION ${INSTALL_SUBDIR_SHARE} COMPONENT AtrinikClient)
endif ()
if (ATRINIK_DISCORD_APPLICATION_ID_FILE)
    install(FILES "${ATRINIK_DISCORD_APPLICATION_ID_NORMALIZED}"
        DESTINATION "${INSTALL_SUBDIR_SHARE}/data"
        RENAME discord-application-id COMPONENT AtrinikClient)
endif ()

include(InstallRequiredSystemLibraries)

set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Fantasy multiplayer online role-playing game")
set(CPACK_PACKAGE_VENDOR "Atrinik Development Team")
set(CPACK_PACKAGE_CONTACT "Atrinik Development Team <admin@atrinik.org>")
set(CPACK_PACKAGE_DESCRIPTION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
set(CPACK_RESOURCE_FILE_LICENSE "${ATRINIK_LICENSE_FILE}")
set(CPACK_PACKAGE_VERSION_MAJOR "${PACKAGE_VERSION_MAJOR}")
set(CPACK_PACKAGE_VERSION_MINOR "${PACKAGE_VERSION_MINOR}")
set(CPACK_PACKAGE_VERSION_PATCH "${PACKAGE_VERSION_PATCH}")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Atrinik")

if (MINGW)
    set(CPACK_PACKAGE_EXECUTABLES "atrinik" "Atrinik")
    set(CPACK_CREATE_DESKTOP_LINKS "atrinik")
endif ()

if (MINGW)
    set(CPACK_PACKAGE_FILE_NAME
        "atrinik-classic-client-${PACKAGE_VERSION}-windows-x86_64")
endif ()

set(CPACK_DEBIAN_PACKAGE_NAME "atrinik")
# Debian owns system libraries; dpkg-shlibdeps adds the linked runtime closure.
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS
    "libsdl3-0 (>= 3.4), libsdl3-image0 (>= 3.2), libsdl3-ttf0 (>= 3.2), libsdl3-mixer0 (>= 3.2.4), libssl3t64 (>= 3.5), ca-certificates, libvulkan1")
if (PACKAGE_TYPE STREQUAL "deb")
    if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
            NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        message(FATAL_ERROR "Classic Debian packages require Linux amd64")
    endif ()
    if (NOT CMAKE_INSTALL_PREFIX STREQUAL "/usr")
        message(FATAL_ERROR "Classic Debian packages require CMAKE_INSTALL_PREFIX=/usr")
    endif ()
    set(CPACK_GENERATOR "DEB")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
    set(CPACK_PACKAGE_FILE_NAME
        "atrinik-classic-client-${PACKAGE_VERSION}-linux-amd64")
    # Exclude sibling protocol development headers and CMake exports.
    set(CPACK_INSTALL_CMAKE_PROJECTS
        "${CMAKE_CURRENT_BINARY_DIR};${CMAKE_PROJECT_NAME};AtrinikClient;/")
endif ()
set(CPACK_DEBIAN_PACKAGE_DESCRIPTION "Fantasy multiplayer online role-playing game with 2.5D graphics\n .\n Homepage: http://www.atrinik.org/")
set(CPACK_DEBIAN_PACKAGE_SECTION "games")

set(CPACK_RPM_PACKAGE_NAME "atrinik")
set(CPACK_RPM_PACKAGE_DESCRIPTION "Fantasy multiplayer online role-playing game with 2.5D graphics\n .\n Homepage: http://www.atrinik.org/")
set(CPACK_RPM_PACKAGE_LICENSE "GNU General Public License (GPL)")
set(CPACK_RPM_PACKAGE_GROUP "Games")

set(CPACK_NSIS_INSTALLED_ICON_NAME "atrinik")
set(CPACK_NSIS_MUI_ICON "${CMAKE_CURRENT_SOURCE_DIR}/textures/icon.ico")
set(CPACK_NSIS_MUI_UNIICON "${CMAKE_CURRENT_SOURCE_DIR}/textures/icon.ico")
set(CPACK_NSIS_DISPLAY_NAME "Atrinik")
set(CPACK_NSIS_MODIFY_PATH "ON")
set(CPACK_NSIS_EXECUTABLES_DIRECTORY ".")

if (${PACKAGE_TYPE} STREQUAL "deb")
    set(CPACK_BINARY_DEB "ON")
elseif (${PACKAGE_TYPE} STREQUAL "nsis")
    set(CPACK_BINARY_NSIS "ON")
elseif (${PACKAGE_TYPE} STREQUAL "rpm")
    set(CPACK_BINARY_RPM "ON")
elseif (${PACKAGE_TYPE} STREQUAL "zip")
    set(CPACK_BINARY_ZIP "ON")
endif (${PACKAGE_TYPE} STREQUAL "deb")

set(CPACK_BINARY_STGZ "OFF")
set(CPACK_BINARY_TGZ "OFF")
set(CPACK_BINARY_TZ "OFF")
include(CPack)

# Configure the .h file with the configuration options (size of long,
# package version, etc).
configure_file(src/include/cmake.h.def src/include/cmake.h)
