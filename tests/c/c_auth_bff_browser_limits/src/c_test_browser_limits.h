/****************************************************************************
 *          C_TEST_BROWSER_LIMITS.H
 *
 *          GClass to test the limits C_AUTH_BFF gives to its browser side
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
GOBJ_DECLARE_GCLASS(C_TEST_BROWSER_LIMITS);

/*
 *  The two BFFs of the test (see main.c), and the port of an IdP that is
 *  never called: no step asks for a token
 */
#define LIMITS_PORT         7911    // one channel, browser_timeout_request 3000, browser_timeout_inactivity 2
#define DEFAULTS_PORT       7912    // one channel, every limit by default
#define IDP_PORT            7913

#define TEST_TIMEOUT_REQUEST    3000    // milliseconds
#define TEST_TIMEOUT_INACTIVITY 2       // seconds

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_browser_limits(void);

extern int browser_limits_reached_end;  // the test ran to its end

#ifdef __cplusplus
}
#endif
