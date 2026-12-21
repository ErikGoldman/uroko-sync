cmake_minimum_required(VERSION 3.16)

# The viewer reads .ktrace files with its own reader (ktrace/), so it builds on its own, with no part of the Rattle
# crates.
project(UrokoSyncTraceViewer
    DESCRIPTION "Dear ImGui viewer for uroko-sync .ktrace captures"
    LANGUAGES C CXX
)

option(UROKO_SYNC_TRACE_VIEWER_ENABLE_AUTOMATION "Build trace viewer socket automation and PNG screenshots" ON)
option(UROKO_SYNC_TRACE_VIEWER_ENABLE_GPROF "Build the trace viewer with gprof instrumentation" OFF)
set(UROKO_SYNC_TRACE_VIEWER_TRACE_DIR "/tmp/uroko-sync-trace" CACHE PATH "Trace directory used by run_uroko_sync_trace_viewer_gprof")
set(UROKO_SYNC_TRACE_VIEWER_BENCHMARK_FRAMES "1200" CACHE STRING "Frame count used by trace viewer benchmark and gprof runs")
set(UROKO_SYNC_TRACE_VIEWER_BENCHMARK_OUT "/tmp/uroko_sync_trace_viewer_benchmark.json" CACHE FILEPATH "Trace viewer benchmark report path")
set(UROKO_SYNC_TRACE_VIEWER_GPROF_OUT "/tmp/uroko_sync_trace_viewer_gprof.txt" CACHE FILEPATH "Trace viewer gprof report path")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED YES)

include(FetchContent)

set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG 3.4
)
FetchContent_MakeAvailable(glfw)

FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.9b
)
FetchContent_MakeAvailable(imgui)

find_package(OpenGL REQUIRED)

function(uroko_sync_trace_viewer_apply_strict_warnings target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /WX)
    else()
        target_compile_options(${target_name} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wconversion
            -Wsign-conversion
            -Werror
        )
    endif()
endfunction()

add_library(uroko_sync_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
)

target_include_directories(uroko_sync_imgui
    PUBLIC
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
)

target_link_libraries(uroko_sync_imgui
    PUBLIC
        glfw
        OpenGL::GL
)

add_library(uroko_sync_ktrace STATIC
    ktrace/ktrace.cpp
)

target_include_directories(uroko_sync_ktrace
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

uroko_sync_trace_viewer_apply_strict_warnings(uroko_sync_ktrace)

add_executable(uroko_sync_trace_viewer
    main.cpp
)

target_link_libraries(uroko_sync_trace_viewer
    PRIVATE
        uroko_sync_ktrace
        uroko_sync_imgui
)

uroko_sync_trace_viewer_apply_strict_warnings(uroko_sync_trace_viewer)

if(UROKO_SYNC_TRACE_VIEWER_ENABLE_AUTOMATION)
    if(NOT EXISTS "${glfw_SOURCE_DIR}/deps/stb_image_write.h")
        message(FATAL_ERROR "UROKO_SYNC_TRACE_VIEWER_ENABLE_AUTOMATION requires stb_image_write.h from GLFW's deps")
    endif()

    target_compile_definitions(uroko_sync_trace_viewer
        PRIVATE
            UROKO_SYNC_TRACE_VIEWER_ENABLE_AUTOMATION=1
    )
    # SYSTEM: stb_image_write.h does not compile cleanly under the viewer's strict warnings.
    target_include_directories(uroko_sync_trace_viewer
        SYSTEM PRIVATE
            ${glfw_SOURCE_DIR}/deps
    )
endif()

if(UROKO_SYNC_TRACE_VIEWER_ENABLE_GPROF)
    if(MSVC)
        message(FATAL_ERROR "UROKO_SYNC_TRACE_VIEWER_ENABLE_GPROF requires GCC or Clang")
    endif()

    find_program(GPROF_EXECUTABLE gprof)
    if(NOT GPROF_EXECUTABLE)
        message(FATAL_ERROR "UROKO_SYNC_TRACE_VIEWER_ENABLE_GPROF requires gprof on PATH for run_uroko_sync_trace_viewer_gprof")
    endif()

    foreach(target_name IN ITEMS uroko_sync_imgui uroko_sync_ktrace uroko_sync_trace_viewer)
        target_compile_options(${target_name} PRIVATE -pg -g -fno-omit-frame-pointer)
        target_link_options(${target_name} PRIVATE -pg)
    endforeach()

    add_custom_target(run_uroko_sync_trace_viewer_gprof
        COMMAND ${CMAKE_COMMAND} -E remove -f gmon.out
        COMMAND $<TARGET_FILE:uroko_sync_trace_viewer>
            --trace-dir ${UROKO_SYNC_TRACE_VIEWER_TRACE_DIR}
            --benchmark
            --benchmark-report ${UROKO_SYNC_TRACE_VIEWER_BENCHMARK_OUT}
            --benchmark-frames ${UROKO_SYNC_TRACE_VIEWER_BENCHMARK_FRAMES}
        COMMAND ${CMAKE_COMMAND}
            -DGPROF_EXECUTABLE=${GPROF_EXECUTABLE}
            -DSTRESS_EXECUTABLE=$<TARGET_FILE:uroko_sync_trace_viewer>
            -DGPROF_OUTPUT=${UROKO_SYNC_TRACE_VIEWER_GPROF_OUT}
            -DPROFILE_DATA=${PROJECT_BINARY_DIR}/gmon.out
            -P ${PROJECT_SOURCE_DIR}/cmake/RunGprof.cmake
        DEPENDS uroko_sync_trace_viewer
        WORKING_DIRECTORY ${PROJECT_BINARY_DIR}
        USES_TERMINAL
    )
endif()
