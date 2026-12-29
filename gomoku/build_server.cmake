# cmake -DTARGET=both -P build_server.cmake
cmake_minimum_required(VERSION 3.20)
set(root "${CMAKE_CURRENT_LIST_DIR}")

if(NOT DEFINED TARGET)
    set(TARGET auto)
endif()

if(NOT "${TARGET}" MATCHES "^(native|cross|both|auto)$")
    message(FATAL_ERROR "Unknown target: ${TARGET}")
endif()

# 当前只支持 Linux -> Windows x86-64 的交叉编译
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    find_program(mingw_cxx x86_64-w64-mingw32-g++)
endif()

if("${TARGET}" STREQUAL "auto")
    if(mingw_cxx)
        set(TARGET both)
    else()
        set(TARGET native)
    endif()
endif()

if(("${TARGET}" STREQUAL "cross" OR "${TARGET}" STREQUAL "both") AND NOT mingw_cxx)
    message(FATAL_ERROR "Cross compilation requires Linux and x86_64-w64-mingw32-g++")
endif()

# 配置、构建、安装产物到dist目录
function(build_server dir)
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${root}" -B "${root}/${dir}"
        -DCMAKE_BUILD_TYPE=Release ${ARGN} COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${root}/${dir}"
        --config Release --parallel COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${root}/${dir}"
        --config Release --prefix "${root}/dist" --strip COMMAND_ERROR_IS_FATAL ANY)
endfunction()

if("${TARGET}" STREQUAL "native" OR "${TARGET}" STREQUAL "both")
    build_server(build)
endif()

if("${TARGET}" STREQUAL "cross" OR "${TARGET}" STREQUAL "both")
    build_server(build-mingw64
        -DCMAKE_SYSTEM_NAME=Windows
        -DCMAKE_SYSTEM_PROCESSOR=x86_64
        "-DCMAKE_CXX_COMPILER=${mingw_cxx}")
endif()
