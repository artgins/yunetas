/****************************************************************************
 *          C_TEST_REFUSED_CARD.H
 *
 *          GClass to test that a connection of C_IEVENT_SRV takes one
 *          identity card: after a refused one it takes no other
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
GOBJ_DECLARE_GCLASS(C_TEST_REFUSED_CARD);

#define TEST_TIMEOUT_IDGOT  1000    // the timeout_idgot of the gates of the test, in milliseconds

/*
 *  A wrong result found by the driver
 */
extern int test_refused_card_failed;

/*
 *  The cards the authentication of the test (main.c) was asked for
 */
extern int test_authentications;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test_refused_card(void);

#ifdef __cplusplus
}
#endif
