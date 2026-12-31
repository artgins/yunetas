/****************************************************************************
 *          C_TEST_PROGRAM_RUNNER.H
 *
 *          The driver of the test of program_runner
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
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_PROGRAM_RUNNER);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_program_runner(void);

/*
 *  The directory of the test in ~/tests_yuneta, and if the store of the
 *  tools has keys: said by main() before the yuno starts
 */
extern const char *test_store;
extern BOOL test_with_keys;

#ifdef __cplusplus
}
#endif
