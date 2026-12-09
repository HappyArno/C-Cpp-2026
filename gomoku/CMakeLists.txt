cmake_minimum_required(VERSION 3.18)
project(gomoku LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Torch REQUIRED)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${TORCH_CXX_FLAGS}")

add_executable(gomoku main.cpp)
target_compile_features(gomoku PRIVATE cxx_std_20)
target_link_libraries(gomoku PRIVATE "${TORCH_LIBRARIES}")