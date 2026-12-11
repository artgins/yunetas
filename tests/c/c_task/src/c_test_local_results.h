/****************************************************************************
 *          C_TEST_LOCAL_RESULTS.H
 *
 *          A gobj_results of test_c_task that works in the same process:
 *          it has no attr "connected", and answers when the test tells it
 *          to (EV_TEST_ANSWER, declared in c_test_results.h).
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
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_LOCAL_RESULTS);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_local_results(void);

#ifdef __cplusplus
}
#endif
