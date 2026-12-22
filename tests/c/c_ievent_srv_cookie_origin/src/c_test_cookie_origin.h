/****************************************************************************
 *          C_TEST_COOKIE_ORIGIN.H
 *
 *          GClass to test the Origin of the upgrade whose cookie
 *          C_IEVENT_SRV takes as the jwt of an identity card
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
GOBJ_DECLARE_GCLASS(C_TEST_COOKIE_ORIGIN);

/*
 *  The cards of the table of cases, which is another one when the yuno has
 *  its own allowed_origins (TEST_YUNO_ALLOWED_ORIGINS, the twin binary)
 */
#ifdef TEST_YUNO_ALLOWED_ORIGINS
    #define REFUSED_CARDS   2
    #define ACCEPTED_CARDS  2
    #define FOREIGN_CARDS   0
#else
    #define REFUSED_CARDS   11
    #define ACCEPTED_CARDS  11
    #define FOREIGN_CARDS   6
#endif

/*
 *  The user of a card with no token at all, and what the authentication of
 *  main.c answers to it when the page that opened the websocket is foreign
 */
#define LOCAL_USER          "local"
#define FOREIGN_COMMENT     "foreign page"

/*
 *  A wrong result found by the driver
 */
extern int test_cookie_origin_failed;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_cookie_origin(void);

#ifdef __cplusplus
}
#endif
