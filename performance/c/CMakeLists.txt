##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(performance C)

##############################################
#   Source
##############################################
add_subdirectory(perf_yev_ping_pong)
add_subdirectory(perf_yev_ping_pong2)
add_subdirectory(perf_c_tcp)
add_subdirectory(perf_c_tcps)
add_subdirectory(perf_auth_bff)
add_subdirectory(perf_ievent)
add_subdirectory(perf_mqtt)
add_subdirectory(perf_timeranger2)
add_subdirectory(perf_tr_treedb)
add_subdirectory(perf_tr_treedb_read)
add_subdirectory(perf_c_treedb)
add_subdirectory(perf_rotatory)
add_subdirectory(perf_mqtt_churn)
add_subdirectory(perf_c_timer)
add_subdirectory(perf_qiogate)
add_subdirectory(perf_replica)
