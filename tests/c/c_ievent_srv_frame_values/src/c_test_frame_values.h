/****************************************************************************
 *          C_TEST_FRAME_VALUES.H
 *
 *          GClasses to test what a frame of a peer may cost to parse
 *          (`max_frame_values` of C_IEVENT_SRV)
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
 *              Constants
 ***************************************************************/
GOBJ_DECLARE_GCLASS(C_TEST_FRAME_VALUES);   // the driver
GOBJ_DECLARE_GCLASS(C_TEST_FRAME_PUB);      // the service of the peers

/*
 *  A wrong result found by the driver
 */
extern int test_frame_values_failed;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_frame_values(void);

#ifdef __cplusplus
}
#endif
