/****************************************************************************
 *          C_TEST5.H
 *
 *          The live replicas of the stores, from replica_sender to
 *          replica_keeper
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
GOBJ_DECLARE_GCLASS(C_TEST5);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_CUT_REPLICA_LINK);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test5(void);

#ifdef __cplusplus
}
#endif
