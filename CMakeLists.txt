# mould3r-core: a library for CMake builds, and the tests, on any platform. The
# Visual Studio projects of Mould3r and the server don't use this file: they
# import m3sim.vcxitems / m3net.vcxitems.
#
#   cmake -S . -B build && cmake --build build && ctest --test-dir build
cmake_minimum_required(VERSION 3.21)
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
find_package(OpenSSL 3.0 REQUIRED)
find_package(OpenMP)   # the fill solver uses every core with it, one without

file(GLOB M3SIM CONFIGURE_DEPENDS m3sim/*.cpp)
file(GLOB M3NET CONFIGURE_DEPENDS m3net/*.cpp)
add_library(m3core STATIC ${M3SIM} ${M3NET})
target_include_directories(m3core PUBLIC m3sim m3net PRIVATE third_party/amgcl)
target_link_libraries(m3core PUBLIC glm::glm Eigen3::Eigen nlohmann_json::nlohmann_json Threads::Threads
    OpenSSL::SSL OpenSSL::Crypto)
if(OpenMP_CXX_FOUND)
    target_link_libraries(m3core PUBLIC OpenMP::OpenMP_CXX)
endif()
if(WIN32)
    target_link_libraries(m3core PUBLIC ws2_32 crypt32 iphlpapi)
endif()

# The 3D mesher, once third_party/m3tetmesh/build_linux.sh has built it. Without
# it everything builds all the same, and a mesh job says that it is missing.
set(M3_MESHER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/m3tetmesh")
set(M3_MESHER_LIB "${M3_MESHER_DIR}/out/lib/libm3tetmesh.so" CACHE FILEPATH "The built mesher; empty: do without")
if(EXISTS "${M3_MESHER_LIB}")
    message(STATUS "3D mesher: ${M3_MESHER_LIB}")
    add_library(m3tetmesh SHARED IMPORTED GLOBAL)
    set_target_properties(m3tetmesh PROPERTIES IMPORTED_LOCATION "${M3_MESHER_LIB}")
    target_include_directories(m3core PRIVATE "${M3_MESHER_DIR}")
    target_compile_definitions(m3core PRIVATE M3_HAVE_TETMESH)
    target_link_libraries(m3core PRIVATE m3tetmesh)
else()
    message(STATUS "3D mesher: not built (third_party/m3tetmesh/build_linux.sh)")
endif()

if(NOT PROJECT_IS_TOP_LEVEL)
    return()
endif()
enable_testing()
foreach(t fill_job_test net_test)
    add_executable(${t} tests/${t}.cpp)
    target_link_libraries(${t} PRIVATE m3core)
    add_test(NAME ${t} COMMAND ${t} "${CMAKE_CURRENT_BINARY_DIR}/scratch-${t}")
    # They compare results bit for bit, which only one thread repeats exactly.
    set_tests_properties(${t} PROPERTIES ENVIRONMENT "OMP_NUM_THREADS=1")
endforeach()
