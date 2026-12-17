cmake_minimum_required(VERSION 3.21)
project(edgetx_simulator LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Import library produced by the firmware build (libedgetx-tx16smk3-simulator.dll.a).
set(EDGETX_SIM_LIB "" CACHE FILEPATH "EdgeTX simulator import library")
if(NOT EXISTS "${EDGETX_SIM_LIB}")
    message(FATAL_ERROR "EDGETX_SIM_LIB is not a file: ${EDGETX_SIM_LIB}")
endif()

# Live card. The one next to the project is used as-is.
set(EDGETX_SD_DIR "${CMAKE_SOURCE_DIR}/sdcard" CACHE PATH "EdgeTX SD card tree")
file(TO_CMAKE_PATH "${EDGETX_SD_DIR}" EDGETX_SD_DIR)
# Only used to fill an empty card. Existing files are kept.
set(EDGETX_SEED_DIR "E:/develop/dev/edgetx_apk/app/src/main/assets/sdcard"
    CACHE PATH "Bundled SD card tree")

get_filename_component(_cxx_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_program(WINDRES_EXE windres HINTS "${_cxx_dir}" "C:/mingw64/bin")
if(NOT WINDRES_EXE)
    message(FATAL_ERROR "windres not found")
endif()
set(_icon_obj "${CMAKE_CURRENT_BINARY_DIR}/edgetx_icon.o")
add_custom_command(
    OUTPUT "${_icon_obj}"
    COMMAND "${WINDRES_EXE}" -O coff
        -i "${CMAKE_CURRENT_SOURCE_DIR}/resources/edgetx.rc"
        -o "${_icon_obj}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/edgetx.rc"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/edgetx.ico"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/resources"
    VERBATIM)
set_source_files_properties("${_icon_obj}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_executable(edgetx_simulator
    src/main.cpp
    src/log.cpp
    src/simu_host.cpp
    src/module_serial.cpp
    src/audio.cpp
    "${_icon_obj}"
)

target_compile_definitions(edgetx_simulator PRIVATE
    "EDGETX_SD_DIR=\"${EDGETX_SD_DIR}\""
    "EDGETX_SEED_DIR=\"${EDGETX_SEED_DIR}\""
)

target_compile_options(edgetx_simulator PRIVATE
    -Wall -Wextra -Wno-unused-parameter
    -finput-charset=UTF-8 -fexec-charset=UTF-8)
target_link_options(edgetx_simulator PRIVATE -pthread)
# The log window is the process console. Leave this OFF to hide it; logs still
# go to module_link.txt. Turn it ON to bring the console back.
option(EDGETX_LOG_CONSOLE "Show the log console window" OFF)
if(NOT EDGETX_LOG_CONSOLE)
    target_link_options(edgetx_simulator PRIVATE -Wl,--subsystem,windows,-e,mainCRTStartup)
endif()

target_link_libraries(edgetx_simulator PRIVATE
    "${EDGETX_SIM_LIB}"
    winmm
    setupapi
    dinput8
    dxguid
)

# The DLL has to sit next to the exe. The build script copies it; this also
# copies it when the import library's sibling DLL is still in the firmware tree.
get_filename_component(_sim_dir "${EDGETX_SIM_LIB}" DIRECTORY)
set(_sim_dll "${_sim_dir}/libedgetx-tx16smk3-simulator.dll")
if(EXISTS "${_sim_dll}")
    add_custom_command(TARGET edgetx_simulator POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${_sim_dll}" "$<TARGET_FILE_DIR:edgetx_simulator>"
        VERBATIM)
endif()
