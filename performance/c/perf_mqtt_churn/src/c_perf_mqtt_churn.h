/****************************************************************************
 *          c_perf_mqtt_churn.h
 *          Perf_mqtt_churn GClass.
 *
 *          The client of perf_mqtt_churn: it connects to the embedded
 *          broker, subscribes a topic and disconnects, again and again.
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
 *              FSM
 ***************************************************************/
/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DECLARE_GCLASS(C_PERF_MQTT_CHURN);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_PERF_NEXT_CONNECTION);

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC int register_c_perf_mqtt_churn(void);

#ifdef __cplusplus
}
#endif
