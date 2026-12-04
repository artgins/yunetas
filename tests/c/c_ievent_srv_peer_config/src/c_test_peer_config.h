/****************************************************************************
 *          C_TEST_PEER_CONFIG.H
 *
 *          GClasses to test what a remote peer may put in the `__config__`
 *          of a subscription: its keys, and their values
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
GOBJ_DECLARE_GCLASS(C_TEST_PEER_CONFIG);        // the driver
GOBJ_DECLARE_GCLASS(C_TEST_PEER_CONFIG_PUB);    // the service subscribed to

/*
 *  A wrong result found by the driver
 */
extern int test_peer_config_failed;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_peer_config(void);

#ifdef __cplusplus
}
#endif
