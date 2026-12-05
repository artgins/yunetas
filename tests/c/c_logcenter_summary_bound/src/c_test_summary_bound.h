/****************************************************************************
 *          C_TEST_SUMMARY_BOUND.H
 *
 *          Driver of the logcenter test: the bound of the summary, and the restart on a queue alarm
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
#define LOGCENTER_PORT  24305
#define LOGCENTER_URL   "udp://127.0.0.1:24305"

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST_SUMMARY_BOUND);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_summary_bound(void);


#ifdef __cplusplus
}
#endif
