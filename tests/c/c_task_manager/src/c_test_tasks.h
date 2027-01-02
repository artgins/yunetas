/****************************************************************************
 *          C_TEST_TASKS.H
 *
 *          Driver of test_c_task_manager, and the gobj_jobs of its task
 *          kinds.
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
GOBJ_DECLARE_GCLASS(C_TEST_TASKS);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_TEST_RUN);        // posted from mt_play: case A starts
GOBJ_DECLARE_EVENT(EV_TEST_SEEN);       // posted: a record that EV_TASK_CHANGED published
GOBJ_DECLARE_EVENT(EV_TEST_HELD);       // posted: a step that holds is in its worker
GOBJ_DECLARE_EVENT(EV_TEST_RESTART);    // posted: case H pauses the manager and plays it again
GOBJ_DECLARE_EVENT(EV_TEST_NO_LIMIT);   // posted: after the last case, keep_history_days 0
GOBJ_DECLARE_EVENT(EV_TEST_SETTLE);     // posted, cases L to S: look when nothing more changes

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_tasks(void);

#ifdef __cplusplus
}
#endif
