/****************************************************************************
 *          c_test_missing_logs.h
 *
 *          Checks which missing log files webstats reports: the tree that
 *          the web server choice requires, and `missing_ok` of the reader.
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
GOBJ_DECLARE_GCLASS(C_TEST_MISSING_LOGS);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_missing_logs(void);

#ifdef __cplusplus
}
#endif
