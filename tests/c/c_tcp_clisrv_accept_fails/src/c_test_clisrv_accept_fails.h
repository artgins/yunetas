/****************************************************************************
 *          C_TEST_CLISRV_ACCEPT_FAILS.H
 *
 *          GClass to test an accept of a clisrv C_TCP that fails (EMFILE)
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
GOBJ_DECLARE_GCLASS(C_TEST_CLISRV_ACCEPT_FAILS);

/*
 *  The limit of open files of the test, soft and hard, set by main()
 *  before the yuno is made: few enough to take them all
 */
#define TEST_NOFILE 256

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_clisrv_accept_fails(void);

extern int clisrv_accept_fails_reached_end;  // the test ran to its end (the yuno did not exit)

#ifdef __cplusplus
}
#endif
