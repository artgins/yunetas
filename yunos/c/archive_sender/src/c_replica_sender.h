/****************************************************************************
 *          c_replica_sender.h
 *          Replica_sender GClass.
 *
 *          Send what changes in the stores of this node to the keeper of their
 *          replicas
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
GOBJ_DECLARE_GCLASS(C_REPLICA_SENDER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_SEND_REPLICA_STEP);
GOBJ_DECLARE_EVENT(EV_LOOK_AT_JOURNALS);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_replica_sender(void);

#ifdef __cplusplus
}
#endif
