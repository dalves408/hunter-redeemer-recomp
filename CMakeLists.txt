# Hunter: The Reckoning - Redeemer (original Xbox, 2003), statically recompiled

cmake_minimum_required(VERSION 3.25)
project(hunter_redeemer LANGUAGES C CXX)

# the release is one .exe: the C runtime is linked in, so players need no Visual C++ redistributable
cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# the SDK: sdk/ here, two folders up inside the SDK's templates, a checkout beside this repository, else downloaded
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/sdk/cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/sdk)
elseif(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/../..)
elseif(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../XboxXBE-Recomp/cmake/XbeRecomp.cmake)
    set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/../XboxXBE-Recomp)
else()
    include(FetchContent)
    FetchContent_Declare(xbe_sdk GIT_REPOSITORY https://github.com/TGP482/XboxXBE-Recomp.git GIT_TAG main)
    FetchContent_MakeAvailable(xbe_sdk)
    set(SDK ${xbe_sdk_SOURCE_DIR})
endif()
include(${SDK}/cmake/XbeRecomp.cmake)

file(GLOB XBE_HOST_SOURCES CONFIGURE_DEPENDS src/*/*.cpp)
list(FILTER XBE_HOST_SOURCES EXCLUDE REGEX "/src/(game|config)/")

# partitions as xbe_symbols wrote them into config/game.toml
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS config/game.toml)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/config/game.toml)
    file(STRINGS config/game.toml GAME_PARTITIONS REGEX "^partitions *=")
    string(REGEX MATCH "[0-9]+" GAME_PARTITIONS "${GAME_PARTITIONS}")
endif()
# no config yet: build.bat writes it with xbe_symbols, the change reconfigures
if(NOT GAME_PARTITIONS)
    set(GAME_PARTITIONS 8)
endif()

# target name = GAME_EXE in build.bat, xbe = GAME_XBE
# test-only switches (one_hit_kills): off in every build players get; scripts\build.ps1 -Testing turns them on
option(HR_TESTING "Build the test-only switches" OFF)
add_xbe_image(HunterRedeemer default.xbe game.toml ${GAME_PARTITIONS} game)
if(WIN32)
    target_sources(HunterRedeemer PRIVATE resources/hunter_redeemer.rc)
endif()
if(NOT WIN32 AND NOT ANDROID)
    # Setup inside the AppImage (src/common/setup_linux.cpp): the LZMA SDK's 7z decoder (public domain) and the texture
    # pack's address, sizes and hashes as the Windows Setup has them
    file(GLOB LZMA_SOURCES CONFIGURE_DEPENDS src/lzma/*.c)
    set_source_files_properties(${LZMA_SOURCES} PROPERTIES COMPILE_OPTIONS "-w;-O2")
    target_sources(HunterRedeemer PRIVATE ${LZMA_SOURCES})
    file(READ installer/texture_payload.iss TEXTURE_PAYLOAD)
    foreach(pair "TextureURL1=HR_TEX_URL" "TextureSHA2561=HR_TEX_SHA" "TextureManifestSHA256=HR_TEX_MANIFEST"
                 "TextureBytes1=HR_TEX_BYTES" "TextureFileCount=HR_TEX_COUNT" "TextureExtractedBytes=HR_TEX_EXTRACTED")
        string(REPLACE "=" ";" pair "${pair}")
        list(GET pair 0 from)
        list(GET pair 1 to)
        if(TEXTURE_PAYLOAD MATCHES "#define ${from} ([^\r\n]+)")
            set_property(SOURCE src/common/setup_linux.cpp APPEND PROPERTY COMPILE_DEFINITIONS "${to}=${CMAKE_MATCH_1}")
        endif()
    endforeach()
endif()
if(HR_TESTING)
    target_compile_definitions(HunterRedeemer PRIVATE HR_TESTING=1)
endif()

if(NOT WIN32)
    return()
endif()

# Config.exe: the settings outside the game, in the menus' look (src/common/hunter_ui.cpp), beside HunterRedeemer.exe
add_executable(Config WIN32 src/config/config.cpp src/common/hunter_ui.cpp resources/hunter_redeemer.rc)
target_link_libraries(Config PRIVATE tomlplusplus::tomlplusplus dwmapi shell32)
target_compile_definitions(Config PRIVATE UNICODE _UNICODE HR_PROGRAM=1)
