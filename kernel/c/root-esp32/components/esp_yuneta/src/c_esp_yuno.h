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

/*
 *  Run `fn(arg)` in the loop of the yuno, the only task that runs the code of
 *  the gobjs. app_main() starts the yuno with it: the loop works in the other
 *  core since the first start.
 *  Example:
 *      static void start_yuno(void *arg)
 *      {
 *          gobj_start(gobj_yuno());
 *          gobj_start(gobj_default_service());
 *          gobj_play(gobj_yuno());
 *      }
 *      run_in_yuno_loop(start_yuno, NULL);     // after the yuno is created
 */
typedef void (*yuno_loop_fn_t)(void *arg);
PUBLIC int run_in_yuno_loop(yuno_loop_fn_t fn, void *arg);

PUBLIC int gobj_post_event(
    hgobj dst,
    gobj_event_t event,
    json_t *kw,  // owned
    hgobj src
);

#ifdef __cplusplus
}
#endif
