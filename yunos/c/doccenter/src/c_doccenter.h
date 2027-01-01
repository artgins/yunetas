/****************************************************************************
 *          c_doccenter.h
 *          Doccenter GClass.
 *
 *          Keep private documents in an encrypted store, and give each one
 *          to who can read it
 *
 *          Copyright (c) 2027, ArtGins.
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
GOBJ_DECLARE_GCLASS(C_DOCCENTER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_SOURCE_UPDATED);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_doccenter(void);

#ifdef __cplusplus
}
#endif
