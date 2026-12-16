/****************************************************************************
 *          c_program_runner.h
 *          Program_runner GClass.
 *
 *          Runs an external program and handles it as a yuno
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
GOBJ_DECLARE_GCLASS(C_PROGRAM_RUNNER);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DECLARE_STATE(ST_PREPARING);
GOBJ_DECLARE_STATE(ST_RUNNING);
GOBJ_DECLARE_STATE(ST_STOPPING);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_START_RUN);
GOBJ_DECLARE_EVENT(EV_STOP_RUN);
GOBJ_DECLARE_EVENT(EV_CHILD_EXITED);
GOBJ_DECLARE_EVENT(EV_OUTPUT_ENDED);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_program_runner(void);

#ifdef __cplusplus
}
#endif
