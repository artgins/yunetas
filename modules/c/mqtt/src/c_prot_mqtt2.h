/****************************************************************************
 *          C_MQTT.H
 *          GClass of MQTT protocol.
 *
 *          Implementation of the MQTT protocol.
 *
 *          Copyright (c) 2025,2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gobj.h>
#include "tr2q_mqtt.h"
#include "mqtt_util.h"

#ifdef __cplusplus
extern "C"{
#endif


/***************************************************************
 *              Constants
 ***************************************************************/
/*
 *  A PUBLISH of QoS 1 or 2 that the upper level answers with a negative is
 *  not acknowledged (after SDK 7.34.57; up to it, it was). A consumer that
 *  relies on it asks:
 *      #ifndef C_PROT_MQTT2_NOT_TAKEN_NOT_ACKNOWLEDGED
 *      #warning "..."
 *      #endif
 */
#define C_PROT_MQTT2_NOT_TAKEN_NOT_ACKNOWLEDGED  1

/***************************************************************
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_PROT_MQTT2);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/*
 *  Like the publish callback. This is called when a message initiated with
 *  cmd_publish has been sent to the broker. "Sent" means different
 *  things depending on the QoS of the message:
 *
 *  QoS 0: The PUBLISH was passed to the local operating system for delivery,
 *         there is no guarantee that it was delivered to the remote broker.
 *  QoS 1: The PUBLISH was sent to the remote broker and the corresponding
 *         PUBACK was received by the client.
 *  QoS 2: The PUBLISH was sent to the remote broker and the corresponding
 *         PUBCOMP was received by the client.
 */
GOBJ_DECLARE_EVENT(EV_MQTT_PUBLISH);

/*
 *  Like the message callback. This is called when a message is received from the
 *  broker and the required QoS flow has completed.
 */
GOBJ_DECLARE_EVENT(EV_MQTT_MESSAGE);

/*
 *  Publish-side / subscribe-side ACL query. c_prot_mqtt2 sends it directly
 *  (gobj_send_event, NOT publish) to the broker (C_MQTT_BROKER); the broker's
 *  handler returns 0 = allowed, <0 = denied.
 *  kw: {client_id, username, topic, access:"write"|"read"}.
 */
GOBJ_DECLARE_EVENT(EV_MQTT_ACL_CHECK);

/*
 *  Like the subscribe callback. This is called when the client receives a
 *  SUBACK message in response to a SUBSCRIBE
 */
GOBJ_DECLARE_EVENT(EV_MQTT_SUBSCRIBE);

/*
 *  Like the unsubscribe callback. This is called when the client receives a
 *  UNSUBACK message in response to an UNSUBSCRIBE.
 */
GOBJ_DECLARE_EVENT(EV_MQTT_UNSUBSCRIBE);


/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_prot_mqtt2(void);


#ifdef __cplusplus
}
#endif
