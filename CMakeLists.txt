cmake_minimum_required(VERSION 3.16)
project(cpptest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cpptest_lib STATIC src/p2_risk/risk.cpp)
target_include_directories(cpptest_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(cpptest_lib PRIVATE -Wall -Wextra -Wpedantic)

add_executable(cpptest main.cpp)
target_link_libraries(cpptest PRIVATE cpptest_lib)
target_compile_options(cpptest PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
find_package(Threads REQUIRED)
add_executable(cpptest_tests tests/test_all.cpp)
target_link_libraries(cpptest_tests PRIVATE cpptest_lib Threads::Threads)
target_compile_options(cpptest_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME cpptest_tests COMMAND cpptest_tests)
