/****************************************************************************
 *          C_TEST9.H
 *
 *          A C_WEBSOCKET server reads a burst of small frames at a
 *          constant depth of the stack, and refuses a fragmented message
 *          bigger than a message can be
 *
 *          Tasks
 *          - Play a C_WEBSOCKET server of ONE channel
 *          - A raw client sends 3000 small text frames in one write: all
 *            delivered, at the same depth of the stack
 *          - It sends a message in three frames: delivered whole
 *          - It sends a message of two frames bigger than the max block:
 *            closed with 1009, ONE warning, nothing delivered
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
GOBJ_DECLARE_GCLASS(C_TEST9);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test9(void);


#ifdef __cplusplus
}
#endif
