# Multiplayer layer (drakan::net): transport seam, protocol v1, authoritative MatchServer, MatchClient.
#   drakan_net      std-only public headers; loopback transport everywhere, UDP transport where raw sockets exist
#   drakan_server   headless dedicated server (no game, no ISO); released as DrakanServer.exe
# See docs/reference/netcode.md.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR) # standalone configure
    cmake_minimum_required(VERSION 3.21)
    project(drakan_net LANGUAGES CXX)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/DrakanComponents.cmake")
drakan_component_begin(net)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    # The standalone build is the shipped dedicated server: every library it links (common, hle, imgui) and the tests
    # get the exploit mitigations too (cmake/CompilerOptions.cmake).
    add_compile_options(${DRAKAN_HARDENING_COMPILE_OPTIONS})
    add_link_options(${DRAKAN_HARDENING_LINK_OPTIONS})
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()
drakan_component_require(common)

# The multiplayer maps (configs/mp_maps.ini) are compiled in as the defaults; the player's own mp_maps.ini and mod packs
# add to them at run time. MSVC limits one string literal to ~16 KB, so the text goes in as 8 KB raw-string pieces.
set(DRAKAN_MP_MAPS_INI "${CMAKE_CURRENT_LIST_DIR}/../../configs/mp_maps.ini")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DRAKAN_MP_MAPS_INI}")
file(READ "${DRAKAN_MP_MAPS_INI}" _mp_maps_text)
string(LENGTH "${_mp_maps_text}" _mp_maps_len)
set(DRAKAN_MP_MAPS_CHUNKS "")
set(_mp_pos 0)
while(_mp_pos LESS _mp_maps_len)
    string(SUBSTRING "${_mp_maps_text}" ${_mp_pos} 8000 _mp_piece)
    string(APPEND DRAKAN_MP_MAPS_CHUNKS "
    + std::string(R\"MPMAPS(${_mp_piece})MPMAPS\")")
    math(EXPR _mp_pos "${_mp_pos} + 8000")
endwhile()
configure_file("${CMAKE_CURRENT_LIST_DIR}/src/ArenaMapsBuiltin.cpp.in" "${CMAKE_CURRENT_BINARY_DIR}/ArenaMapsBuiltin.cpp" @ONLY)

add_library(drakan_net STATIC
    src/Protocol.cpp
    src/LoopbackTransport.cpp
    src/MatchServer.cpp
    src/MatchClient.cpp
    src/ArenaMaps.cpp
    src/GameModes.cpp
    src/CampaignLevels.cpp
    src/CoopCharacters.cpp
    src/ServerConfig.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/ArenaMapsBuiltin.cpp")
add_library(drakan::net ALIAS drakan_net)
target_include_directories(drakan_net PUBLIC include)
target_link_libraries(drakan_net PRIVATE drakan::common drakan::options)
drakan_harden(drakan_net)

# Raw UDP does not exist in the browser; a WebSocket / WebRTC Transport joins here for the web build.
if(NOT EMSCRIPTEN)
    target_sources(drakan_net PRIVATE src/UdpTransport.cpp)
    target_compile_definitions(drakan_net PUBLIC DRAKAN_NET_HAVE_UDP=1)
    if(WIN32)
        target_link_libraries(drakan_net PUBLIC ws2_32)
    endif()

    # The server's admin layer (settings, console commands, the listener), shared by the window, the console and the
    # tests. The window (Win32 + Direct3D 11 + Dear ImGui) is Windows only; elsewhere the server runs the console.
    # ModFolder reads manifests and explicitly selected maps/*.ini files through drakan::hle.
    drakan_component_require(hle)
    add_library(drakan_server_host STATIC server/ServerHost.cpp server/ServerSettings.cpp server/LocalAddresses.cpp
                                          server/ModFolder.cpp server/SaveStore.cpp server/ServerSetup.cpp)
    target_include_directories(drakan_server_host PUBLIC server)
    target_link_libraries(drakan_server_host PUBLIC drakan_net drakan::common PRIVATE drakan::hle drakan::options)
    drakan_harden(drakan_server_host)

    add_executable(drakan_server server/main.cpp)
    target_link_libraries(drakan_server PRIVATE drakan_server_host drakan::options)
    drakan_harden(drakan_server)
    if(WIN32)
        # Two programs from server/main.cpp, both with the window: drakan_server (console subsystem, shipped as
        # DrakanServerConsole.exe: terminals, scripts, the harness) and drakan_server_window (GUI subsystem, shipped as
        # DrakanServer.exe: Explorer starts it without a console window).
        drakan_component_require(imgui)
        add_executable(drakan_server_window WIN32 server/main.cpp)
        target_link_libraries(drakan_server_window PRIVATE drakan_server_host drakan::options)
        target_compile_definitions(drakan_server_window PRIVATE DRAKAN_SERVER_GUI_SUBSYSTEM=1)
        drakan_harden(drakan_server_window)
        if(MSVC)
            target_link_options(drakan_server_window PRIVATE /ENTRY:mainCRTStartup) # keep main(), no WinMain
        endif()
        foreach(server_target drakan_server drakan_server_window)
            target_sources(${server_target} PRIVATE server/ServerWindow.cpp server/ServerTheme.cpp server/DrakanServer.rc)
            target_compile_definitions(${server_target} PRIVATE DRAKAN_SERVER_WINDOW=1)
            # third_party/fonts: the vendored Gelasio faces (OFL), compressed into sources.
            target_include_directories(${server_target} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../third_party/fonts")
            # Direct2D renders the site's SVGs. WIC decodes maps. Shell / COM provide streams and pickers.
            target_link_libraries(${server_target} PRIVATE drakan::imgui_dx11 d3d11 dxgi d2d1 shlwapi windowscodecs ole32 shell32
                                                           uuid)
        endforeach()
        # The arena map pictures (tracked and SHA-pinned in scripts/repository_guard.py, shipped in the builder kit too)
        # become resources of DrakanServer.exe, one per file, named after it: Hill_of_Fire__ground_.png ->
        # HILL_OF_FIRE__GROUND_. The console program's window draws the cards without pictures.
        file(GLOB DRAKAN_MAP_PICTURES CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../../scripts/buildtool/kit/art/maps/*.png")
        set(DRAKAN_MAP_PICTURES_RC "// Generated by runtime/net/CMakeLists.txt: the map pictures of the server window.\n")
        foreach(picture IN LISTS DRAKAN_MAP_PICTURES)
            get_filename_component(picture_name "${picture}" NAME_WE)
            string(TOUPPER "${picture_name}" picture_name)
            string(REGEX REPLACE "[^A-Z0-9]" "_" picture_name "${picture_name}")
            file(REAL_PATH "${picture}" picture)
            string(APPEND DRAKAN_MAP_PICTURES_RC "${picture_name} RCDATA \"${picture}\"\n")
        endforeach()
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/MapPictures.rc" CONTENT "${DRAKAN_MAP_PICTURES_RC}")
        target_sources(drakan_server_window PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/MapPictures.rc")
        set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/MapPictures.rc" PROPERTIES OBJECT_DEPENDS
                                    "${DRAKAN_MAP_PICTURES}")
    endif()
endif()

if(DRAKAN_BUILD_RUNTIME_TESTS)
    # world::toPlayerState / fromPlayerState against the real wire type (world is a test-only dependency here).
    drakan_component_require(world)
    add_executable(net_pose_bridge_test tests/pose_bridge_test.cpp)
    target_link_libraries(net_pose_bridge_test PRIVATE drakan_net drakan::world drakan::options)
    add_test(NAME net_pose_bridge_test COMMAND net_pose_bridge_test)

    add_executable(net_protocol_test tests/protocol_test.cpp)
    target_link_libraries(net_protocol_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_protocol_test COMMAND net_protocol_test)

    add_executable(net_match_test tests/match_test.cpp)
    target_link_libraries(net_match_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_match_test COMMAND net_match_test)

    add_executable(net_server_config_test tests/server_config_test.cpp)
    target_link_libraries(net_server_config_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_server_config_test COMMAND net_server_config_test)
    # The server.ini shipped in the DrakanServer release zip must load without errors.
    target_compile_definitions(net_server_config_test PRIVATE
        DRAKAN_SERVER_INI="${CMAKE_CURRENT_LIST_DIR}/server/server.ini")

    add_executable(net_server_control_test tests/server_control_test.cpp)
    target_link_libraries(net_server_control_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_server_control_test COMMAND net_server_control_test)

    add_executable(net_lobby_test tests/lobby_test.cpp)
    target_link_libraries(net_lobby_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_lobby_test COMMAND net_lobby_test)

    add_executable(net_coop_test tests/coop_test.cpp)
    target_link_libraries(net_coop_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_coop_test COMMAND net_coop_test)

    add_executable(net_arena_test tests/arena_test.cpp)
    target_link_libraries(net_arena_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_arena_test COMMAND net_arena_test)

    add_executable(net_modes_test tests/modes_test.cpp)
    target_link_libraries(net_modes_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_modes_test COMMAND net_modes_test)

    add_executable(net_custom_rules_test tests/custom_rules_test.cpp)
    target_link_libraries(net_custom_rules_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_custom_rules_test COMMAND net_custom_rules_test)

    add_executable(net_results_modes_test tests/results_modes_test.cpp)
    target_link_libraries(net_results_modes_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_results_modes_test COMMAND net_results_modes_test)

    add_executable(net_map_vote_test tests/map_vote_test.cpp)
    target_link_libraries(net_map_vote_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_map_vote_test COMMAND net_map_vote_test)

    add_executable(net_loopback_e2e_test tests/loopback_e2e_test.cpp)
    target_link_libraries(net_loopback_e2e_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_loopback_e2e_test COMMAND net_loopback_e2e_test)

    # Hostile input: decoder and server fuzzing, rate limits, the password budget, the UDP cookie handshake.
    add_executable(net_security_test tests/security_test.cpp)
    target_link_libraries(net_security_test PRIVATE drakan_net drakan::options)
    add_test(NAME net_security_test COMMAND net_security_test)

    if(NOT EMSCRIPTEN)
        add_executable(net_udp_smoke_test tests/udp_smoke_test.cpp)
        target_link_libraries(net_udp_smoke_test PRIVATE drakan_net drakan::options)
        add_test(NAME net_udp_smoke_test COMMAND net_udp_smoke_test)
        # Scripted client over real UDP: scripts/harness/dedicated_server_check.py drives it against drakan_server.
        add_executable(drakan_netbot tests/netbot.cpp)
        target_link_libraries(drakan_netbot PRIVATE drakan_net drakan::options)
        set_tests_properties(net_udp_smoke_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
        # The admin command layer of drakan_server, and README.txt / server.ini naming every command and setting.
        add_executable(net_server_host_test tests/server_host_test.cpp)
        target_link_libraries(net_server_host_test PRIVATE drakan_server_host drakan::options)
        target_compile_definitions(net_server_host_test PRIVATE
            DRAKAN_SERVER_INI="${CMAKE_CURRENT_LIST_DIR}/server/server.ini"
            DRAKAN_SERVER_README="${CMAKE_CURRENT_LIST_DIR}/server/README.txt")
        add_test(NAME net_server_host_test COMMAND net_server_host_test)
        # Long-running hostile input against every decoder, the server, the client, the UDP layer, mod pack zips and
        # the text and save files the server reads; ctest runs it for two seconds (`--seconds N --seed S` for more).
        add_executable(net_fuzz_test tests/fuzz_test.cpp)
        target_link_libraries(net_fuzz_test PRIVATE drakan_server_host drakan::hle drakan::options)
        add_test(NAME net_fuzz_test COMMAND net_fuzz_test --seconds 2)
    endif()
endif()
