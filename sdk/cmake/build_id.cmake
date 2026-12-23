# cmake -DROOT=<repo> -DSDK=<sdk> -DOUT=<header> -DTESTING=<ON|OFF> -P build_id.cmake
# What two PCs must have in common to play together online: a number from the sources that decide what the game does.
# It is the same for the Windows, Linux and Android builds of one version, unlike anything of the executables.
file(GLOB_RECURSE files
    ${ROOT}/config/*.toml ${ROOT}/src/game/*.cpp ${ROOT}/src/game/*.h ${SDK}/xdk/*.toml ${SDK}/tools/recomp/*.cpp ${SDK}/tools/recomp/*.h
    ${SDK}/runtime/app/*.cpp ${SDK}/runtime/app/*.h ${SDK}/runtime/cpu/*.cpp ${SDK}/runtime/cpu/*.h ${SDK}/runtime/cpu/*.c
    ${SDK}/runtime/kernel/*.cpp ${SDK}/runtime/kernel/*.h ${SDK}/runtime/xdk/*.cpp ${SDK}/runtime/xdk/*.h
    ${SDK}/runtime/audio/*.h ${SDK}/external/core-math/*.c ${SDK}/external/core-math/*.h)
set(lines "testing ${TESTING}\n")
foreach(f ${files})
    file(READ "${f}" text)
    string(REPLACE "\r" "" text "${text}")
    string(SHA256 h "${text}")
    get_filename_component(name "${f}" NAME)
    list(APPEND lines "${name} ${h}")
endforeach()
list(SORT lines COMPARE STRING CASE SENSITIVE)
string(SHA256 all "${lines}")
string(SUBSTRING "${all}" 0 16 id)
file(WRITE ${OUT}.new "#pragma once\n#include <cstdint>\ninline constexpr uint64_t kOnlineBuildId = 0x${id}ull;\n")
execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OUT}.new ${OUT})
