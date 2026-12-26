/****************************************************************************
 *          c_replica_keeper.h
 *          Replica_keeper GClass.
 *
 *          Keep the live replicas of the stores that the replica_senders of
 *          other nodes send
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
GOBJ_DECLARE_GCLASS(C_REPLICA_KEEPER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_REPLICA_FRAME);
GOBJ_DECLARE_EVENT(EV_REPLICA_CHANNEL_CLOSED);
GOBJ_DECLARE_EVENT(EV_REPLICA_ANSWER);
GOBJ_DECLARE_EVENT(EV_KEEP_REPLICAS_STEP);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_replica_keeper(void);

#ifdef __cplusplus
}
#endif
