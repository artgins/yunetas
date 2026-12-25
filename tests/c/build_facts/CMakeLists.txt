##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_build_facts NONE)

##############################################
#   Test
#   What a binary says of its build (tools/cmake/build_facts.cmake), on a
#   small project made for it: see test_build_facts.sh
##############################################
add_test(
    NAME build_facts
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_build_facts.sh
)
set_tests_properties(build_facts PROPERTIES TIMEOUT 120)
