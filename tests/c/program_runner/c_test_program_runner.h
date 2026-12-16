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

#ifdef __cplusplus
}
#endif
