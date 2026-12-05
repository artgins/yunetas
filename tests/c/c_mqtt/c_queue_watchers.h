/****************************************************************************
 *          C_QUEUE_WATCHERS.H
 *
 *          Driver of the test of the inotify instances that the queues of the
 *          clients of the broker hold. See c_queue_watchers.c.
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
GOBJ_DECLARE_GCLASS(C_QUEUE_WATCHERS);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_queue_watchers(void);


#ifdef __cplusplus
}
#endif
