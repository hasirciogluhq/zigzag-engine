cmake_minimum_required(VERSION 3.25)
project(sdk_test CXX)

find_package(zigzag-engine REQUIRED)

add_executable(sdk_test main.cpp)
target_link_libraries(sdk_test PRIVATE zigzag::engine)
zigzag_deploy(sdk_test MODULES vars ASSETS assets)

enable_testing()
add_test(NAME sdk_test COMMAND sdk_test)
