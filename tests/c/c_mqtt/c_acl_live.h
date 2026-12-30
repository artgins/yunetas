/****************************************************************************
 *          C_ACL_LIVE.H
 *
 *          Driver of the test of a change of the read ACL with the
 *          subscriptions alive.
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
GOBJ_DECLARE_GCLASS(C_ACL_LIVE);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_acl_live(void);

/***************************************************************
 *              Data
 ***************************************************************/
extern int checks_traced;   // EV_CHECK_SUBSCRIPTIONS in the machine trace of the broker, counted by the main


#ifdef __cplusplus
}
#endif
