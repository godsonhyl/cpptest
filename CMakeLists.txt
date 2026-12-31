cmake_minimum_required(VERSION 3.16)
project(cpptest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cpptest_lib STATIC
    p2_risk/risk.cpp
    p5_reservation/reservation_risk.cpp
    p6_state/order_state.cpp
    p7_orderbook/order_book.cpp
    p8_ratelimit/rate_limiter.cpp
)
# Every problem is a self-contained top-level directory; common/ holds shared types.
target_include_directories(cpptest_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/common
)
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

add_executable(cpptest_tests_p5_p6 tests/test_p5_p6.cpp)
target_link_libraries(cpptest_tests_p5_p6 PRIVATE cpptest_lib Threads::Threads)
target_compile_options(cpptest_tests_p5_p6 PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME cpptest_tests_p5_p6 COMMAND cpptest_tests_p5_p6)

add_executable(cpptest_tests_p7_p10 tests/test_p7_p10.cpp)
target_link_libraries(cpptest_tests_p7_p10 PRIVATE cpptest_lib Threads::Threads)
target_compile_options(cpptest_tests_p7_p10 PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME cpptest_tests_p7_p10 COMMAND cpptest_tests_p7_p10)
