cmake_minimum_required(VERSION 3.15)
project(kill_fuck_dpi VERSION 2.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/W4 /O2 /EHsc /utf-8)
else()
    add_compile_options(-Wall -Wextra -O2)
endif()

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)

set(CORE_SOURCES
    src/main.cpp
    src/ProtocolParser.cpp
    src/DesyncEngine.cpp
    src/ConfigManager.cpp
    src/HostlistManager.cpp
    src/ServiceController.cpp
)

if (WIN32)
    enable_language(RC)
    include_directories(${CMAKE_CURRENT_SOURCE_DIR})
    link_directories(${CMAKE_CURRENT_SOURCE_DIR}/lib)
    add_executable(dpi_bypass
        assets/app.rc
        ${CORE_SOURCES}
        src/GuiManager.cpp
        src/MatchRoute.cpp
    )
    target_compile_definitions(dpi_bypass PRIVATE UNICODE _UNICODE)
    include(CTest)
    if(BUILD_TESTING)
        add_executable(packet_tests tests/test_desync_integrity.cpp
            src/ConfigManager.cpp src/HostlistManager.cpp src/ProtocolParser.cpp src/DesyncEngine.cpp)
        target_link_libraries(packet_tests PRIVATE WinDivert ws2_32)
        add_executable(gui_tests tests/test_gui.cpp src/GuiManager.cpp src/ConfigManager.cpp src/MatchRoute.cpp assets/app.rc)
        target_compile_definitions(gui_tests PRIVATE UNICODE _UNICODE)
        target_link_libraries(gui_tests PRIVATE comctl32 dwmapi shell32 user32 gdi32 winmm iphlpapi ws2_32 WinDivert)
        add_custom_command(TARGET gui_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/WinDivert.dll"
                "$<TARGET_FILE_DIR:gui_tests>")
        add_test(NAME gui COMMAND gui_tests)
        add_test(NAME gui_manual_start COMMAND gui_tests --manual)
        add_custom_command(TARGET packet_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/WinDivert.dll"
                "$<TARGET_FILE_DIR:packet_tests>")
        add_test(NAME packets COMMAND packet_tests)
        add_test(NAME config_check COMMAND dpi_bypass --check)
    endif()
    target_link_libraries(dpi_bypass PRIVATE
        WinDivert
        iphlpapi
        winmm
        ws2_32
        advapi32
        shell32
        comctl32
        user32
        gdi32
        dwmapi
    )
    add_custom_command(TARGET dpi_bypass POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/WinDivert.dll"
            "$<TARGET_FILE_DIR:dpi_bypass>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/WinDivert64.sys"
            "$<TARGET_FILE_DIR:dpi_bypass>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/verify.ps1"
            "$<TARGET_FILE_DIR:dpi_bypass>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/config.ini"
            "$<TARGET_FILE_DIR:dpi_bypass>"
        COMMENT "Копирование WinDivert runtime файлов и конфигурации в папку вывода"
    )
else()
    add_executable(dpi_bypass
        ${CORE_SOURCES}
        src/LinuxPacketDriver.cpp
    )
    find_package(Threads REQUIRED)
    target_link_libraries(dpi_bypass PRIVATE Threads::Threads)
    add_custom_command(TARGET dpi_bypass POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/config.ini"
            "$<TARGET_FILE_DIR:dpi_bypass>"
        COMMENT "Копирование конфигурации в папку вывода"
    )
endif()

add_custom_command(TARGET dpi_bypass POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/lists" "$<TARGET_FILE_DIR:dpi_bypass>/lists")
