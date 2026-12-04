/****************************************************************************
 *          c_tcp.h
 *
 *          TCP Transport: tcp,ssl,...
 *          Low level linux with io_uring
 *
 *          Copyright (c) 2023 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gobj.h>
#include <ytls.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_TCP);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
/*
 *  Between a clisrv of the new method and its C_TCP_S (`tcp_s`), sent,
 *  never published: the accept of a clisrv is its own, the port and its
 *  retries are the server's (see "An accept that fails" in c_tcp.c).
 */
GOBJ_DECLARE_EVENT(EV_ACCEPT_FAILED);       // clisrv -> C_TCP_S: its accept failed, kw {"errno"}
GOBJ_DECLARE_EVENT(EV_ACCEPT_AGAIN);        // C_TCP_S -> clisrv: start your accept if it failed, tell of the next
GOBJ_DECLARE_EVENT(EV_ACCEPT_RECOVERED);    // clisrv -> C_TCP_S: its first accept since EV_ACCEPT_AGAIN

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_tcp(void);

// PUBLIC int send_clear_data(hytls ytls, hsskt sskt, gbuffer_t *gbuf);

#ifdef __cplusplus
}
#endif
