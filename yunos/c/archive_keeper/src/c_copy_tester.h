/****************************************************************************
 *          c_copy_tester.h
 *          Copy_tester GClass.
 *
 *          Test that the copies of a keeper can be restored, one at a time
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
GOBJ_DECLARE_GCLASS(C_COPY_TESTER);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DECLARE_STATE(ST_TESTING);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_TEST_COPY);
GOBJ_DECLARE_EVENT(EV_TEST_NEXT);
GOBJ_DECLARE_EVENT(EV_COPY_TESTED);
GOBJ_DECLARE_EVENT(EV_TEST_EXITED);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_copy_tester(void);

#ifdef __cplusplus
}
#endif
