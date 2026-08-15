cmake_minimum_required(VERSION 2.8.12)
project(LeapPCX)

if(CMAKE_COMPILER_IS_GNUCXX)
	set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++11")
endif()

# Windows XP SP1 minimum target
if(WIN32)
    add_definitions(-D_WIN32_WINNT=0x0501)
    add_definitions(-DWINVER=0x0501)
endif()

# Find Qt 5.6.2
find_package(Qt5 REQUIRED COMPONENTS Core Widgets)

set(CMAKE_AUTOMOC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

# Make resources/ visible as a header search path so EmulatorCore.cpp can
# include "resources/test_frame.h" without specifying an absolute path.
# test_frame.h is intentionally NOT added to HEADERS — it is a data-only
# header included exclusively by EmulatorCore.cpp and must not be MOC'd.
include_directories(${CMAKE_SOURCE_DIR})

set(SOURCES
    main.cpp
    frontend/MainWindow.cpp
    frontend/ConsoleWidget.cpp
    frontend/DebuggerWidget.cpp
    frontend/RegisterWidget.cpp
    frontend/BusDebugger.cpp
    frontend/HexViewerWidget.cpp
    frontend/DisplayWidget.cpp
	frontend/EmulatorPanel.cpp
    core/EmulatorCore.cpp
    core/ArcDisasm.cpp
    core/Tracer.cpp
    core/hw/Bus.cpp
    core/hw/Cpu.cpp
    core/hw/Ppu.cpp
    core/hw/Audio.cpp
    core/hw/Ram.cpp
    core/hw/RomLoader.cpp
    core/hw/CartLoader.cpp
)

set(HEADERS
    frontend/MainWindow.h
    frontend/ConsoleWidget.h
    frontend/DebuggerWidget.h
    frontend/RegisterWidget.h
    frontend/BusDebugger.h
    frontend/HexViewerWidget.h
    frontend/DisplayWidget.h
	frontend/EmulatorPanel.h
    core/EmulatorCore.h
    core/ArcDisasm.h
    core/Tracer.h
    core/hw/Bus.h
    core/hw/Cpu.h
    core/hw/Ppu.h
    core/hw/Audio.h
    core/hw/Ram.h
    core/hw/RomLoader.h
    core/hw/CartLoader.h
)

# ---------------------------------------------------------------------------
# Platform icon handling
# ---------------------------------------------------------------------------

qt5_add_resources(QRC_SOURCES resources/icons.qrc)
list(APPEND SOURCES ${QRC_SOURCES})

if(WIN32)
    set(RC_FILE "${CMAKE_SOURCE_DIR}/app.rc")
    set(RC_OBJ  "${CMAKE_CURRENT_BINARY_DIR}/app_rc.o")

    get_filename_component(COMPILER_DIR "${CMAKE_C_COMPILER}" DIRECTORY)
    find_program(WINDRES_EXECUTABLE
        NAMES windres i686-w64-mingw32-windres
        HINTS "${COMPILER_DIR}"
        DOC "windres resource compiler"
    )

    if(NOT WINDRES_EXECUTABLE)
        message(FATAL_ERROR "windres not found. Make sure MinGW bin dir is in PATH.")
    endif()

    add_custom_command(
        OUTPUT  "${RC_OBJ}"
        COMMAND "${WINDRES_EXECUTABLE}"
                --input  "${RC_FILE}"
                --output "${RC_OBJ}"
                --output-format=coff
                --include-dir "${CMAKE_SOURCE_DIR}"
        DEPENDS "${RC_FILE}" "${CMAKE_SOURCE_DIR}/resources/leappcx.ico"
        COMMENT "Compiling Windows resources"
    )

    list(APPEND SOURCES "${RC_OBJ}")
endif()

# ---------------------------------------------------------------------------

add_executable(LeapPCX WIN32 ${SOURCES} ${HEADERS})

target_link_libraries(LeapPCX
    Qt5::Core
    Qt5::Widgets
)

if(WIN32)
    target_link_libraries(LeapPCX winmm)
endif()
