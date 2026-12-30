/****************************************************************************
 *          c_copy_keeper.h
 *          Copy_keeper GClass.
 *
 *          Keep the copies of the stores, and of the directories, that the
 *          copy_senders of other nodes send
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
GOBJ_DECLARE_GCLASS(C_COPY_KEEPER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_COPY_FRAME);
GOBJ_DECLARE_EVENT(EV_COPY_CHANNEL_CLOSED);
GOBJ_DECLARE_EVENT(EV_COPY_ANSWER);
GOBJ_DECLARE_EVENT(EV_KEEP_COPIES_STEP);
GOBJ_DECLARE_EVENT(EV_LOOK_AT_COPIES);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_copy_keeper(void);

#ifdef __cplusplus
}
#endif
