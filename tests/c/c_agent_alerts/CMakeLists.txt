##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_c_agent_alerts NONE)

##############################################
#   Test
#   The real agent and the real emailsender (their build dirs), run in
#   namespaces of their own and driven by a peer written in python. The yuno
#   that says the alerts is the one of c_agent_yuno_status.
#   77: what it needs is not on this machine (skipped, said why)
##############################################
add_test(
    NAME ${PROJECT_NAME}
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/run_test.sh
        ${CMAKE_SOURCE_DIR}/yunos/c/yuno_agent/build/yuneta_agent
        $<TARGET_FILE:status_teller>
        ${CMAKE_SOURCE_DIR}/yunos/c/emailsender/build/emailsender
)
set_tests_properties(${PROJECT_NAME} PROPERTIES SKIP_RETURN_CODE 77)
