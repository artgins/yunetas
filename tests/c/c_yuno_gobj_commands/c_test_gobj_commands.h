/****************************************************************************
 *          C_TEST_GOBJ_COMMANDS.H
 *
 *          Asks its yuno for disable-gobj, reset-all-traces and
 *          remove-persistent-attrs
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
GOBJ_DECLARE_GCLASS(C_TEST_GOBJ_COMMANDS);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_gobj_commands(void);

#ifdef __cplusplus
}
#endif
