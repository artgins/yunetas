/****************************************************************************
 *          c_task_manager.h
 *          Task_manager GClass.
 *
 *          The long tasks of a yuno, as a service: each one a C_TASK with
 *          a record that clients see, follow and command.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gobj.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TASK_MANAGER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_TASK_CHANGED);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_task_manager(void);

#ifdef __cplusplus
}
#endif
