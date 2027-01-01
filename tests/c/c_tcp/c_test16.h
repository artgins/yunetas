/****************************************************************************
 *          C_TEST16.H
 *
 *          A class to test C_TCP: a client whose host does not resolve
 *
 *          Copyright (c) 2027, ArtGins.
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
/*
 *  A label of a name of DNS has 63 bytes at most (RFC 1035): this one has
 *  64, so no resolver asks the network for it
 */
#define LABEL_16    "abcdefghijklmnop"
#define HOST_THAT_DOES_NOT_RESOLVE  LABEL_16 LABEL_16 LABEL_16 LABEL_16 ".example"

/*
 *  The answers for this one are of the test (--wrap)
 */
#define HOST_THAT_RESOLVES_LATER    "later.example"

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TEST16);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_test16(void);


#ifdef __cplusplus
}
#endif
