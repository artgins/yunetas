/****************************************************************************
 *          C_TEST_SERVER_REQUESTS.H
 *
 *          GClass to test which links serve the commands and the stats
 *          requests of their server through a C_IEVENT_CLI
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
GOBJ_DECLARE_GCLASS(C_TEST_SERVER_REQUESTS);

/*
 *  A wrong result found by the driver
 */
extern int test_server_requests_failed;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_server_requests(void);

#ifdef __cplusplus
}
#endif
