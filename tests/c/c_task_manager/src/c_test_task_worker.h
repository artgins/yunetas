/****************************************************************************
 *          C_TEST_TASK_WORKER.H
 *
 *          The worker of the tasks of test_c_task_manager.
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
GOBJ_DECLARE_GCLASS(C_TEST_TASK_WORKER);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_TEST_STEP);       // in: {step, answer}, do a step
GOBJ_DECLARE_EVENT(EV_TEST_RELEASE);    // in: the step that holds ends
GOBJ_DECLARE_EVENT(EV_TEST_REPLY);      // posted to itself: the result, in the next turn
GOBJ_DECLARE_EVENT(EV_TEST_REOPEN);     // in: its link opens again, EV_ON_OPEN

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_task_worker(void);

#ifdef __cplusplus
}
#endif
