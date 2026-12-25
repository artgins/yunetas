/****************************************************************************
 *          C_TEST4.H
 *
 *          The copies of a store and of a directory, from copy_sender to
 *          copy_keeper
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
GOBJ_DECLARE_GCLASS(C_TEST4);
GOBJ_DECLARE_GCLASS(C_HAND_GATE);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test4(void);
PUBLIC int register_c_hand_gate(void);

#ifdef __cplusplus
}
#endif
