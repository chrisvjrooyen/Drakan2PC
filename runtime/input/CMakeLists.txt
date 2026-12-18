# Mouse, keyboard and controller input module (drakan::input). Windows: Raw Input, XInput (loaded dynamically) and
# DirectInput 8.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR) # standalone configure
    cmake_minimum_required(VERSION 3.21)
    project(drakan_input LANGUAGES CXX)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/DrakanComponents.cmake")
drakan_component_begin(input)
drakan_component_require(common)

# The drakan_input.ini schema (keys, value rules, name tables, default file): no dependencies and platform free, so the
# settings and ui libraries link it without the rest of the input module.
add_library(drakan_input_ini STATIC src/IniSchema.cpp src/ControllerIcons.cpp)
add_library(drakan::input_ini ALIAS drakan_input_ini)
target_include_directories(drakan_input_ini PUBLIC include)
target_link_libraries(drakan_input_ini PRIVATE drakan::common drakan::options)

add_library(drakan_input STATIC
    src/Config.cpp
    src/FrameInput.cpp
    src/PadSynth.cpp
    src/Script.cpp
    src/HostInput.cpp
    src/ControllerMap.cpp
    src/ControllerReports.cpp
    src/DirectInputPads.cpp
    src/ThreadBoost.cpp
    src/CpuAffinity.cpp
    src/MenuMouse.cpp
    src/DrakanInput.cpp
    src/BowAim.cpp
    src/DragonLock.cpp
    src/DragonSteer.cpp
    src/QuickSlots.cpp)
add_library(drakan::input ALIAS drakan_input)
# third_party/sdl-gamepad-db: SDL's DirectInput controller mappings (data only).
target_include_directories(drakan_input PUBLIC include
    PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../third_party/sdl-gamepad-db")
if(WIN32)
    target_link_libraries(drakan_input PUBLIC user32 dinput8 dxguid hid)
endif()
target_link_libraries(drakan_input PUBLIC drakan_input_ini PRIVATE drakan::common drakan::options)

if(DRAKAN_BUILD_RUNTIME_TESTS)
    add_executable(menu_mouse_inventory_test tests/menu_mouse_inventory_tests.cpp)
    target_link_libraries(menu_mouse_inventory_test PRIVATE drakan_input drakan::options)
    add_executable(menu_mouse_map_test tests/menu_mouse_map_tests.cpp)
    target_link_libraries(menu_mouse_map_test PRIVATE drakan_input drakan::options)
    if(MSVC)
        target_compile_options(menu_mouse_map_test PRIVATE /WX)
    endif()
    add_executable(input_ini_schema_test tests/ini_schema_tests.cpp)
    target_link_libraries(input_ini_schema_test PRIVATE drakan_input drakan::common drakan::options)
    add_test(NAME input_ini_schema_test COMMAND input_ini_schema_test)
    add_executable(controller_test tests/controller_tests.cpp)
    target_link_libraries(controller_test PRIVATE drakan_input drakan::options)
    add_test(NAME controller_test COMMAND controller_test)
    add_executable(input_test tests/input_test.cpp)
    target_link_libraries(input_test PRIVATE drakan_input drakan::options)
    add_test(NAME input_test COMMAND input_test)
    add_executable(directional_attack_mode_test tests/directional_attack_mode_tests.cpp)
    target_link_libraries(directional_attack_mode_test PRIVATE drakan_input drakan::options)
    add_test(NAME directional_attack_mode_test COMMAND directional_attack_mode_test)
    add_executable(bow_aim_test tests/bow_aim_tests.cpp)
    target_link_libraries(bow_aim_test PRIVATE drakan_input drakan::options)
    add_test(NAME bow_aim_test COMMAND bow_aim_test)
    add_test(NAME menu_mouse_inventory_test COMMAND menu_mouse_inventory_test)
    add_test(NAME menu_mouse_map_test COMMAND menu_mouse_map_test)
    add_executable(inventory_views_test tests/inventory_views_tests.cpp)
    target_link_libraries(inventory_views_test PRIVATE drakan_input drakan::options)
    add_test(NAME inventory_views_test COMMAND inventory_views_test)
    add_executable(cpu_affinity_test tests/cpu_affinity_tests.cpp)
    target_link_libraries(cpu_affinity_test PRIVATE drakan_input drakan::options)
    add_test(NAME cpu_affinity_test COMMAND cpu_affinity_test)
    add_executable(dragon_steer_test tests/dragon_steer_tests.cpp)
    target_link_libraries(dragon_steer_test PRIVATE drakan_input drakan::options)
    add_test(NAME dragon_steer_test COMMAND dragon_steer_test)
    add_executable(dragon_lock_test tests/dragon_lock_tests.cpp)
    target_link_libraries(dragon_lock_test PRIVATE drakan_input drakan::options)
    add_test(NAME dragon_lock_test COMMAND dragon_lock_test)
    add_executable(quick_slots_test tests/quick_slots_tests.cpp)
    target_link_libraries(quick_slots_test PRIVATE drakan_input drakan::options)
    add_test(NAME quick_slots_test COMMAND quick_slots_test)
    add_executable(gamepad_combat_test tests/gamepad_combat_tests.cpp)
    target_link_libraries(gamepad_combat_test PRIVATE drakan_input drakan::options)
    add_test(NAME gamepad_combat_test COMMAND gamepad_combat_test)
    if(WIN32)
        # Prints the connected controller and what it sends (controller_probe [seconds]); not a test.
        add_executable(controller_probe tests/controller_probe.cpp)
        target_link_libraries(controller_probe PRIVATE drakan_input drakan::options)
        add_executable(input_live tests/live_window.cpp)
        target_link_libraries(input_live PRIVATE drakan_input user32 gdi32 drakan::options)
    endif()
endif()
