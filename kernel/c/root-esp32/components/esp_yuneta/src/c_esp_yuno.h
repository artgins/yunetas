/****************************************************************************
 *          c_esp_yuno.h
 *
 *          GClass __yuno__
 *          Low level esp-idf
 *
 *          Copyright (c) 2023 Niyamaka.
 *          Copyright (c) 2024, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gobj.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
/*
 *  Stack of the tasks of the port, in bytes. Every task that can log needs
 *  8 KB: one log takes 5 KB, and a stack that overflows writes over the
 *  memory next to it with no warning. The loop runs the actions of all the
 *  gobjs, and logs from deep inside them.
 */
#define YUNETA_TASK_STACK_SIZE  (8*1024)
#define YUNETA_LOOP_STACK_SIZE  (12*1024)

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_YUNO);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DECLARE_STATE(ST_YUNO_NETWORK_OFF);
GOBJ_DECLARE_STATE(ST_YUNO_NETWORK_ON);
GOBJ_DECLARE_STATE(ST_YUNO_TIME_ON);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_YUNO_TIME_ON);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_esp_yuno(void);

PUBLIC int gobj_post_event(
    hgobj dst,
    gobj_event_t event,
    json_t *kw,  // owned
    hgobj src
);

#ifdef __cplusplus
}
#endif
