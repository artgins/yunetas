/****************************************************************************
 *          C_TRANGER.H
 *          Resource GClass.
 *
 *          Resources with tranger
 *
 *          Copyright (c) 2020 Niyamaka.
 *          Copyright (c) 2024, ArtGins.
 *          All Rights Reserved.
 *
 *          Wrapper over tranger
 *
 ****************************************************************************/
#pragma once

#include <gobj.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TRANGER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_TRANGER_ADD_RECORD);
GOBJ_DECLARE_EVENT(EV_TRANGER_RECORD_ADDED);

/*
 *  When is what the store wrote in its disk? EV_TRANGER_SYNC asks, with an
 *  empty kw, and EV_TRANGER_SYNCED answers to the subscribers, in another
 *  turn of the loop:
 *
 *      {"gen": 1234, "result": 0}
 *
 *  0: what the store had written while tranger2_write_gen() was `gen`, or
 *  less, is in the disk. -1 (logged): it is not, and it may never be: do
 *  not ack it. EV_TRANGER_SYNCED is published only when somebody asked.
 */
GOBJ_DECLARE_EVENT(EV_TRANGER_SYNC);
GOBJ_DECLARE_EVENT(EV_TRANGER_SYNCED);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_tranger(void);


#ifdef __cplusplus
}
#endif
