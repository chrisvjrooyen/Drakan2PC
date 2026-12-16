# Project-wide compiler flags for Drakan's own targets.
#
# Dependencies fetched with FetchContent (raylib, fmt, libdwarf, ...) and the generated game code do not get these
# flags. Link `drakan::options` (PRIVATE) into every library / executable we own:
#
#   target_link_libraries(my_lib PRIVATE drakan::options)
#
# Warnings are advisory: nothing here turns a warning into an error. Player builds (Build-Drakan.ps1) turn them off
# with DRAKAN_COMPILER_WARNINGS=OFF: they are for developers and would bury the build's progress in noise.
if(TARGET drakan_options)
    return()
endif()

add_library(drakan_options INTERFACE)
add_library(drakan::options ALIAS drakan_options)

option(DRAKAN_COMPILER_WARNINGS "Compile Drakan's own targets with warnings (/W4, -Wall -Wextra); OFF silences them" ON)

if(MSVC) # cl.exe and clang-cl
    if(DRAKAN_COMPILER_WARNINGS)
        target_compile_options(drakan_options INTERFACE /W4)
    else()
        target_compile_options(drakan_options INTERFACE /W0)
    endif()
    target_compile_options(drakan_options INTERFACE /permissive- /utf-8 /Zc:__cplusplus)
    target_compile_definitions(drakan_options INTERFACE _CRT_SECURE_NO_WARNINGS)
elseif(DRAKAN_COMPILER_WARNINGS)
    target_compile_options(drakan_options INTERFACE -Wall -Wextra)
else()
    target_compile_options(drakan_options INTERFACE -w)
endif()

# Exploit mitigations for the code that reads the network: the dedicated server, drakan::net and its tests.
#   MSVC: /GS (stack cookies), /sdl (extra checks), /guard:cf (Control Flow Guard), ASLR with high entropy, DEP, and
#         CET shadow stack compatibility where the linker knows /CETCOMPAT.
#   Linux (GCC / Clang): stack protector, _FORTIFY_SOURCE, PIE, full RELRO, no executable stack, stack clash
#         protection and CET (-fcf-protection) where the compiler has them.
# DRAKAN_HARDENING_COMPILE_OPTIONS / DRAKAN_HARDENING_LINK_OPTIONS hold the flags; drakan_harden(<target>) applies them
# (link options only to executables). The game's own executable does not get /guard:cf: Control Flow Guard checks
# every indirect call, and the recompiled code dispatches guest functions through function pointers on its hottest
# path (docs/reference/netcode.md, Security).
set(DRAKAN_HARDENING_COMPILE_OPTIONS "")
set(DRAKAN_HARDENING_LINK_OPTIONS "")
if(MSVC)
    include(CheckLinkerFlag)
    list(APPEND DRAKAN_HARDENING_COMPILE_OPTIONS /GS /sdl /guard:cf)
    list(APPEND DRAKAN_HARDENING_LINK_OPTIONS /guard:cf /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT)
    check_linker_flag(CXX /CETCOMPAT DRAKAN_LINKER_HAS_CETCOMPAT)
    if(DRAKAN_LINKER_HAS_CETCOMPAT)
        list(APPEND DRAKAN_HARDENING_LINK_OPTIONS /CETCOMPAT)
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    include(CheckCXXCompilerFlag)
    include(CheckCXXSourceCompiles)
    list(APPEND DRAKAN_HARDENING_COMPILE_OPTIONS -fstack-protector-strong)
    list(APPEND DRAKAN_HARDENING_LINK_OPTIONS -pie -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack)
    foreach(flag -fstack-clash-protection -fcf-protection=full)
        string(MAKE_C_IDENTIFIER "DRAKAN_CXX_HAS${flag}" var)
        check_cxx_compiler_flag(${flag} ${var})
        if(${var})
            list(APPEND DRAKAN_HARDENING_COMPILE_OPTIONS ${flag})
        endif()
    endforeach()
    # Some distributions (Ubuntu) already define _FORTIFY_SOURCE (2 or 3) when optimising: keep theirs.
    set(CMAKE_REQUIRED_FLAGS "-O2")
    check_cxx_source_compiles("#ifndef _FORTIFY_SOURCE\n#error\n#endif\nint main() { return 0; }"
                              DRAKAN_CXX_FORTIFY_BY_DEFAULT)
    unset(CMAKE_REQUIRED_FLAGS)
    if(NOT DRAKAN_CXX_FORTIFY_BY_DEFAULT)
        list(APPEND DRAKAN_HARDENING_COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Debug>>:-D_FORTIFY_SOURCE=2>")
    endif()
endif()

function(drakan_harden)
    foreach(target ${ARGN})
        target_compile_options(${target} PRIVATE ${DRAKAN_HARDENING_COMPILE_OPTIONS})
        set_property(TARGET ${target} PROPERTY POSITION_INDEPENDENT_CODE ON)
        get_target_property(type ${target} TYPE)
        if(type STREQUAL "EXECUTABLE")
            target_link_options(${target} PRIVATE ${DRAKAN_HARDENING_LINK_OPTIONS})
        endif()
    endforeach()
endfunction()

# Make a test / tool executable behave like the rest of the project and keep assert() active in Release builds.
function(drakan_enable_asserts target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /UNDEBUG)
    else()
        target_compile_options(${target} PRIVATE -UNDEBUG)
    endif()
endfunction()
