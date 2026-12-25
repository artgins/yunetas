/****************************************************************************
 *          c_copy_sender.h
 *          Copy_sender GClass.
 *
 *          Send the copies of the stores of this node, and the directories
 *          that go with them, to the keeper of the copies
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
GOBJ_DECLARE_GCLASS(C_COPY_SENDER);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DECLARE_STATE(ST_SENDING_COPY);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_SEND_COPY_STEP);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_copy_sender(void);

#ifdef __cplusplus
}
#endif
