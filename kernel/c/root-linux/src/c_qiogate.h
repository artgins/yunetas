/****************************************************************************
 *          C_QIOGATE.H
 *          Qiogate GClass.
 *
 *          IOGate with persistent queue
 *
 *          Copyright (c) 2020 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gobj.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_QIOGATE);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
/*
 *  EV_SEND_MESSAGE answers 0 when the queue has the message, and a power cut
 *  can still lose it: the disk has it later. A sender that acknowledges it
 *  to somebody else (a device that then forgets it) puts any json of its own
 *  in the `__temp__` of the message, which is never saved:
 *
 *      json_t *kw_send = json_pack("{s:s, s:i, s:{s:{s:s, s:I}}}",
 *          "id", "DVES_40AC66", "temperature", 21,
 *          "__temp__", "ack", "channel", channel, "ack_id", ack_id
 *      );
 *      gobj_send_event(priv->gobj_output_side, EV_SEND_MESSAGE, kw_send, gobj);
 *
 *  and acknowledges when it comes back, in EV_QUEUE_SYNCED:
 *
 *      {"result": 0, "acks": [{"channel": "input-1", "ack_id": 17}, ...]}
 *
 *  0: those messages are in the disk. -1 (logged): they may never be. Do not
 *  acknowledge them: their sender must send them again. An `ack` comes back
 *  once, in another turn of the loop, and never if EV_SEND_MESSAGE answered
 *  -1 or if the gate stops before. It asks nothing of the config: any
 *  `sync_ms` will do, 0 too.
 */
GOBJ_DECLARE_EVENT(EV_QUEUE_SYNCED);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_qiogate(void);

#ifdef __cplusplus
}
#endif
