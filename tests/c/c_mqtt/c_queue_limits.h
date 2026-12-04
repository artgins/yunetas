/****************************************************************************
 *          C_QUEUE_LIMITS.H
 *
 *          Driver of the test of max_queued_messages and max_queued_bytes:
 *          the queue of a subscriber that takes nothing is bounded.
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
GOBJ_DECLARE_GCLASS(C_QUEUE_LIMITS);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_queue_limits(void);


#ifdef __cplusplus
}
#endif
