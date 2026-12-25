/****************************************************************************
 *          C_TEST10.H
 *
 *          What a C_WEBSOCKET server sends last arrives before the close
 *
 *          Tasks
 *          - Play a C_WEBSOCKET server
 *          - Raw peers get a refusal, a Close frame, the echo of theirs,
 *            and a big message sent just before the drop of the host
 *          - Each one must see the end of the connection, not a reset
 *          - Shutdown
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
GOBJ_DECLARE_GCLASS(C_TEST10);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_LATE);     // posted in the turn the server closes

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test10(void);


#ifdef __cplusplus
}
#endif
