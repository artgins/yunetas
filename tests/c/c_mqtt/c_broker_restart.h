/****************************************************************************
 *          C_BROKER_RESTART.H
 *
 *          Driver of the test of the sessions that were connected when the
 *          broker died: at its next start they are closed.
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
GOBJ_DECLARE_GCLASS(C_BROKER_RESTART);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_broker_restart(void);

/*
 *  The run of the driver, set by main() before the yuno starts:
 *  1, the broker that dies (a child process); 2, the one that starts again
 */
extern int broker_restart_phase;


#ifdef __cplusplus
}
#endif
