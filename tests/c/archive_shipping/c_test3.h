/****************************************************************************
 *          C_TEST3.H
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
GOBJ_DECLARE_GCLASS(C_TEST3);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_CUT_LINK);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test3(void);

#ifdef __cplusplus
}
#endif
