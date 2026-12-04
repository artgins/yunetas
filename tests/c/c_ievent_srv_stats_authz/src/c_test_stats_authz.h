/****************************************************************************
 *          C_TEST_STATS_AUTHZ.H
 *
 *          GClass to test the authorization of the stats requests of a peer
 *          (C_IEVENT_SRV, enable_stats_authz)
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
GOBJ_DECLARE_GCLASS(C_TEST_STATS_AUTHZ);

/*
 *  A wrong result found by the driver
 */
extern int test_stats_authz_failed;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_stats_authz(void);

#ifdef __cplusplus
}
#endif
