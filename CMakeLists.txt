# mould3r-core: the tests, on any platform. Mould3r and the server don't use
# this file: their Visual Studio projects import m3sim.vcxitems / m3net.vcxitems.
#
#   cmake -S . -B build && cmake --build build && ctest --test-dir build
cmake_minimum_required(VERSION 3.20)
project(mould3r_core CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(glm CONFIG REQUIRED)
find_package(Eigen3 CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(Threads REQUIRED)

file(GLOB M3SIM CONFIGURE_DEPENDS m3sim/*.cpp)
file(GLOB M3NET CONFIGURE_DEPENDS m3net/*.cpp)
add_library(m3core STATIC ${M3SIM} ${M3NET})
target_include_directories(m3core PUBLIC m3sim m3net PRIVATE third_party/amgcl)
target_link_libraries(m3core PUBLIC glm::glm Eigen3::Eigen nlohmann_json::nlohmann_json Threads::Threads)
if(WIN32)
    target_link_libraries(m3core PUBLIC ws2_32)
endif()

enable_testing()
foreach(t fill_job_test net_test)
    add_executable(${t} tests/${t}.cpp)
    target_link_libraries(${t} PRIVATE m3core)
    add_test(NAME ${t} COMMAND ${t} "${CMAKE_CURRENT_BINARY_DIR}/scratch-${t}")
endforeach()
