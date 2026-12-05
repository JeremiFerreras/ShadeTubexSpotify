cmake_minimum_required(VERSION 3.25)
project(ShadeTube VERSION 0.15.0 LANGUAGES CXX C)   # C: the vendored Xiph decoders

# Fast Windows CI links can use LLVM's MSVC-compatible linker without changing the compiler or ABI.
# Keep this opt-in: ordinary developer and distribution builds retain Microsoft's link.exe by default.
option(ST_ENABLE_LTO "Enable MSVC whole-program optimization (/GL + /LTCG) in Release builds" ON)
option(ST_USE_LLD "Use LLVM lld-link for Windows executable links (requires CMake 3.29+)" OFF)
if(WIN32 AND ST_USE_LLD)
    if(NOT MSVC)
        message(FATAL_ERROR "ST_USE_LLD currently requires the MSVC compiler ABI.")
    endif()
    if(CMAKE_VERSION VERSION_LESS 3.29)
        message(FATAL_ERROR "ST_USE_LLD requires CMake 3.29 or newer; found ${CMAKE_VERSION}.")
    endif()
    if(ST_ENABLE_LTO)
        message(FATAL_ERROR "lld-link cannot consume MSVC /GL objects. Configure ST_ENABLE_LTO=OFF for the fast-link profile.")
    endif()

    find_program(ST_LLD_LINKER
        NAMES lld-link.exe lld-link
        HINTS
            "$ENV{ProgramFiles}/LLVM/bin"
            "$ENV{ProgramFiles}/Microsoft Visual Studio/2022/Enterprise/VC/Tools/Llvm/bin"
            "$ENV{ProgramFiles}/Microsoft Visual Studio/2022/Professional/VC/Tools/Llvm/bin"
            "$ENV{ProgramFiles}/Microsoft Visual Studio/2022/Community/VC/Tools/Llvm/bin"
        REQUIRED
    )
    # With the MSVC frontend, CMake invokes the linker tool directly (not through cl.exe).
    set(CMAKE_C_USING_LINKER_LLD "${ST_LLD_LINKER}" CACHE FILEPATH "LLVM COFF linker used by CMake" FORCE)
    set(CMAKE_CXX_USING_LINKER_LLD "${ST_LLD_LINKER}" CACHE FILEPATH "LLVM COFF linker used by CMake" FORCE)
    set(CMAKE_C_USING_LINKER_MODE TOOL)
    set(CMAKE_CXX_USING_LINKER_MODE TOOL)
    set(CMAKE_LINKER_TYPE LLD CACHE STRING "Use LLVM lld-link for Windows executables" FORCE)
    message(STATUS "ShadeTube fast-link profile: ${ST_LLD_LINKER} (MSVC /GL + /LTCG disabled)")
endif()

# sccache needs embedded MSVC debug information instead of a shared compiler PDB for Debug configurations.
# This does not add debug information to Release builds.
if(MSVC)
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")   # static CRT: single exe
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Windows (MSVC) is the main platform; Linux (GCC 13+ / Clang, GTK4 + GLib) is being ported module by module (see
# "Linux modules" below and docs/DEVELOPMENT.md 1 and 3.83).
if(WIN32)
    set(ST_LINUX OFF)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(ST_LINUX ON)
    set(ST_MAC OFF)
elseif(APPLE)
    # macOS reuses the Linux (POSIX / GLib / GTK4 / cairo) sources from Homebrew; ST_MAC swaps in the few _mac files
    # where Linux-only APIs (D-Bus, PulseAudio, /proc, eventfd, WebKitGTK...) are used.
    set(ST_LINUX ON)
    set(ST_MAC ON)
    enable_language(OBJCXX)
else()
    message(FATAL_ERROR "ShadeTube builds on Windows, Linux and macOS.")
endif()

if(ST_LINUX)
    # Linux system libraries (Ubuntu: see docs/DEVELOPMENT.md 1 for the apt packages). Modules that need more (GTK,
    # FFmpeg, WebKitGTK...) look them up in their own CMakeLists.txt the same way (pkg_check_modules + IMPORTED_TARGET).
    find_package(PkgConfig REQUIRED)
    find_package(Threads REQUIRED)
    pkg_check_modules(ST_GLIB REQUIRED IMPORTED_TARGET glib-2.0>=2.72 gio-2.0 gobject-2.0)   # main loop, GIO, Unicode
    pkg_check_modules(ST_SECRET REQUIRED IMPORTED_TARGET libsecret-1)                       # secrets at rest (DPAPI's job)
    find_package(CURL 7.80 REQUIRED)                                                          # HTTP (WinHTTP's job)
    find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto)                                        # hashes, HMAC, AES (bcrypt's job)
endif()

# ---- YoutubeExplode (the user's C++ port) ----------------------------------------------------
set(YTE_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(YTE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
if(WIN32)
    set(YTE_HTTP_BACKEND "WINHTTP" CACHE STRING "" FORCE)
else()
    set(YTE_HTTP_BACKEND "CURL" CACHE STRING "" FORCE)
endif()
add_subdirectory(external/YoutubeExplode EXCLUDE_FROM_ALL)
# QR codes (the phone remote control's pairing code): Nayuki's generator, vendored unchanged (MIT).
add_subdirectory(external/qrcodegen EXCLUDE_FROM_ALL)
# Built-in Opus / Vorbis decoding (YouTube's Opus-in-WebM, local Ogg files, Ogg radio), independent of what Media
# Foundation has installed: the Xiph reference libraries, decoder parts only, vendored unchanged (BSD-3-Clause).
add_subdirectory(external/libogg EXCLUDE_FROM_ALL)
add_subdirectory(external/libopus EXCLUDE_FROM_ALL)
add_subdirectory(external/opusfile EXCLUDE_FROM_ALL)
add_subdirectory(external/libvorbis EXCLUDE_FROM_ALL)

# ---- Common compile settings for our own targets ----------------------------------------------
add_library(st_options INTERFACE)
target_include_directories(st_options INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/external/YoutubeExplode/third_party)   # nlohmann/json
if(MSVC)
    target_compile_options(st_options INTERFACE /W4 /utf-8 /permissive- /Zc:__cplusplus /bigobj /MP
        /wd4100   # unreferenced parameter (virtual overrides)
        /wd4324)  # structure padded due to alignment specifier
    target_compile_definitions(st_options INTERFACE
        UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
        _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A00000B)
    # Keep per-translation-unit Release optimisation and dead-code folding in every Release build.
    target_compile_options(st_options INTERFACE $<$<CONFIG:Release,RelWithDebInfo>:/Gy /Gw /O2>)
    target_link_options(st_options INTERFACE $<$<CONFIG:Release,RelWithDebInfo>:/OPT:REF /OPT:ICF>)
    # Whole-program optimisation is valuable for final distribution builds but makes the final link much slower.
    # CI and iterative development can disable only LTCG while retaining /O2 and the linker optimisations above.
    if(ST_ENABLE_LTO)
        target_compile_options(st_options INTERFACE $<$<CONFIG:Release,RelWithDebInfo>:/GL>)
        target_link_options(st_options INTERFACE $<$<CONFIG:Release,RelWithDebInfo>:/LTCG>)
    endif()
else()
    # GCC / Clang. Sources are UTF-8 (Turkish text in literals); wchar_t is 32-bit here (UTF-32 std::wstring).
    target_compile_options(st_options INTERFACE
        -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
        $<$<COMPILE_LANG_AND_ID:CXX,GNU>:-finput-charset=UTF-8 -fexec-charset=UTF-8>
        -pthread)
    target_link_libraries(st_options INTERFACE Threads::Threads ${CMAKE_DL_LIBS})
    if(ST_MAC)
        # The Linux sources on macOS: a few glibc names mapped to Darwin's (src/compat/mac/MacCompat.h).
        target_include_directories(st_options BEFORE INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src/compat/mac)
        target_compile_options(st_options INTERFACE
            "$<$<COMPILE_LANGUAGE:CXX,OBJCXX>:SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/src/compat/mac/MacCompat.h>")
    endif()
    # Release: drop what nothing references (single, smaller executable); -O2 / -O3 and NDEBUG come from CMake.
    target_compile_options(st_options INTERFACE
        $<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-ffunction-sections -fdata-sections>)
    if(APPLE)
        target_link_options(st_options INTERFACE $<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-Wl,-dead_strip>)
    else()
        target_link_options(st_options INTERFACE
            $<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-Wl,--gc-sections> -Wl,--as-needed)
    endif()
endif()

# Embedding assets/ into an executable (Linux: st_embed_assets(); Windows: the .rc files of src/app and the tests).
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Assets.cmake)

if(WIN32 AND ST_USE_LLD)
    # A tiny explicit target lets the build script validate the LLD toolchain before compiling hundreds of files.
    set(_st_lld_smoke_source "${CMAKE_CURRENT_BINARY_DIR}/lld_link_smoke.cpp")
    file(WRITE "${_st_lld_smoke_source}" "int main() { return 0; }\n")
    add_executable(st_lld_link_smoke EXCLUDE_FROM_ALL "${_st_lld_smoke_source}")
    target_link_options(st_lld_link_smoke PRIVATE /OPT:REF /OPT:ICF)
endif()

if(WIN32)
    # WebView2 (Spotify sp_dc login window). Downloads the SDK at configure time and links the STATIC loader so
    # the app stays a single self-contained exe. Needs the Evergreen WebView2 Runtime at run time (Win 11 ships it).
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/WebView2.cmake)
endif()

# ---- Linux modules -------------------------------------------------------------------------------------------------
# The Linux port goes module by module: on Linux a module below is added only once it compiles there. Each agent / owner
# turns its own module ON when it builds on Linux (one line each, kept apart so merges don't conflict). Windows always
# builds everything. A module that is ON must only link modules that are ON.
set(ST_LINUX_core ON)

set(ST_LINUX_catalog ON)

set(ST_LINUX_musicbrainz ON)

set(ST_LINUX_spotify ON)

set(ST_LINUX_youtube ON)

set(ST_LINUX_ytmusic ON)

set(ST_LINUX_audio ON)

set(ST_LINUX_recognize ON)

set(ST_LINUX_lyrics ON)

set(ST_LINUX_player ON)   # links st_audio: a Linux program using st_player needs ST_LINUX_audio ON

set(ST_LINUX_gfx ON)

set(ST_LINUX_video ON)    # FFmpeg decoding for video mode (the app needs it, docs/DEVELOPMENT.md 3.84)

set(ST_LINUX_ui ON)

set(ST_LINUX_app ON)

function(st_add_module name)
    if(WIN32 OR ST_LINUX_${name})
        add_subdirectory(src/${name})
    endif()
endfunction()

st_add_module(core)
st_add_module(catalog)
st_add_module(musicbrainz)
st_add_module(spotify)
st_add_module(youtube)
st_add_module(ytmusic)
st_add_module(audio)
st_add_module(recognize)
st_add_module(lyrics)
st_add_module(player)
st_add_module(gfx)
st_add_module(video)
st_add_module(ui)
st_add_module(app)
if(WIN32)
    add_subdirectory(src/setup)   # ShadeTubeSetup.exe (packs the app built above); Linux: package managers install
endif()

option(ST_BUILD_TESTS "Build developer test programs" ON)
if(ST_BUILD_TESTS)
    add_subdirectory(tests)
endif()

# Linux packages (AppImage / Flatpak / .deb), owned by the packaging files under cmake/.
if(UNIX AND NOT APPLE)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/LinuxPackaging.cmake OPTIONAL)
endif()
