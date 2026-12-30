cmake_minimum_required(VERSION 3.18)
project(NVLoadTimeProfiler VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# FNV is 32-bit only — must build with: cmake -A Win32 ..
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(WARNING "FalloutNV is 32-bit! Configure with: cmake -A Win32 ..")
endif()

# Source files
set(SOURCES
    src/main.cpp
    src/Profiler.cpp
    src/ESPProfiler.cpp
)

set(HEADERS
    src/NVSE_PluginAPI.h
    src/Profiler.h
    src/ESPProfiler.h
    src/Hook.h
    src/TrampolinePool.h
    src/SystemInfo.h
    src/Config.h
    src/ModuleInfo.h
)

# Build as shared library (DLL)
add_library(${PROJECT_NAME} SHARED
    ${SOURCES}
    ${HEADERS}
    exports.def
)

target_include_directories(${PROJECT_NAME} PRIVATE src)

# Compiler definitions
target_compile_definitions(${PROJECT_NAME} PRIVATE
    _CRT_SECURE_NO_WARNINGS
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

# Link Windows libraries
target_link_libraries(${PROJECT_NAME} PRIVATE
    Shell32.lib
    Version.lib
)

# Dynamic runtime (/MD) for compatibility with NVSE
set_target_properties(${PROJECT_NAME} PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
)

# Output DLL named with 00 prefix so NVSE loads us before other plugins
set_target_properties(${PROJECT_NAME} PROPERTIES
    OUTPUT_NAME "00NVLoadTimeProfiler"
    PREFIX ""
)

# Optional: deploy to FNV game directory after build
# Set FNV_GAME_DIR via: cmake -DFNV_GAME_DIR="C:/Games/FalloutNV" -A Win32 ..
set(FNV_GAME_DIR "" CACHE PATH "Path to Fallout New Vegas game directory")
if(FNV_GAME_DIR)
    set(DEPLOY_DIR "${FNV_GAME_DIR}/Data/NVSE/Plugins")
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${DEPLOY_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:${PROJECT_NAME}>
            "${DEPLOY_DIR}/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/package/Data/NVSE/Plugins/NVLoadTimeProfiler.json"
            "${DEPLOY_DIR}/"
        COMMENT "Deploying to ${DEPLOY_DIR}"
    )
endif()

# Optional: deploy to MO2 mod folder after build
# Uncomment and adjust the path:
# set(MO2_MOD_DIR "C:/Games/MO2/mods/NV Load Time Profiler/Data/NVSE/Plugins")
# add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
#     COMMAND ${CMAKE_COMMAND} -E make_directory "${MO2_MOD_DIR}"
#     COMMAND ${CMAKE_COMMAND} -E copy_if_different
#         $<TARGET_FILE:${PROJECT_NAME}>
#         "${MO2_MOD_DIR}/"
# )
