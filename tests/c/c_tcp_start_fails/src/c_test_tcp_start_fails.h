/****************************************************************************
 *          C_TEST_TCP_START_FAILS.H
 *
 *          Driver of test_c_tcp_start_fails: the reads and the accepts of
 *          a C_TCP that do not start
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
GOBJ_DECLARE_GCLASS(C_TEST_TCP_START_FAILS);

/*
 *  The binary and its port. test_c_tcp_start_fails_legacy (CMakeLists.txt)
 *  is built from the same sources with LEGACY_METHOD, its own name and its
 *  own port: its C_TCP_S has a child_tree_filter (the legacy method)
 */
#ifndef TEST_APP_NAME
    #define TEST_APP_NAME   "test_c_tcp_start_fails"    // must be the executable's name
#endif
#ifndef SERVER_PORT
    #define SERVER_PORT     24331
#endif
#define STR_(x)             #x
#define STR(x)              STR_(x)

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_tcp_start_fails(void);

extern int tcp_start_fails_reached_end;  // the test ran to its end (the yuno did not exit)

#ifdef __cplusplus
}
#endif
