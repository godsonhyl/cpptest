cmake_minimum_required(VERSION 3.16)
project(cpptest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cpptest_lib STATIC
    src/p2_risk/risk.cpp
    src/p5_reservation/reservation_risk.cpp
    src/p6_state/order_state.cpp
    src/p7_orderbook/order_book.cpp
    src/p8_ratelimit/rate_limiter.cpp
)
# All code lives under src/: each problem is a self-contained directory; src/common/ holds shared types.
target_include_directories(cpptest_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/common
)
target_compile_options(cpptest_lib PRIVATE -Wall -Wextra -Wpedantic)

add_executable(cpptest src/main.cpp)
target_link_libraries(cpptest PRIVATE cpptest_lib)
target_compile_options(cpptest PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
find_package(Threads REQUIRED)
add_executable(cpptest_tests src/tests/test_all.cpp)
target_link_libraries(cpptest_tests PRIVATE cpptest_lib Threads::Threads)
target_compile_options(cpptest_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME cpptest_tests COMMAND cpptest_tests)

add_executable(cpptest_tests_p5_p6 src/tests/test_p5_p6.cpp)
target_link_libraries(cpptest_tests_p5_p6 PRIVATE cpptest_lib Threads::Threads)
target_compile_options(cpptest_tests_p5_p6 PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME cpptest_tests_p5_p6 COMMAND cpptest_tests_p5_p6)

add_executable(cpptest_tests_p7_p10 src/tests/test_p7_p10.cpp)
target_link_libraries(cpptest_tests_p7_p10 PRIVATE cpptest_lib Threads::Threads)
target_compile_options(cpptest_tests_p7_p10 PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME cpptest_tests_p7_p10 COMMAND cpptest_tests_p7_p10)

add_executable(cpptest_tests_p11_p18 src/tests/test_p11_p18.cpp)
target_link_libraries(cpptest_tests_p11_p18 PRIVATE cpptest_lib Threads::Threads)
target_compile_options(cpptest_tests_p11_p18 PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME cpptest_tests_p11_p18 COMMAND cpptest_tests_p11_p18)
