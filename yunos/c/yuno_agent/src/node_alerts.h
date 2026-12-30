/****************************************************************************
 *          node_alerts.h
 *
 *          What somebody has to look at in the node, and the email that says
 *          it: a yuno that ended and the agent did not stop it, a yuno
 *          degraded, and the alerts of the yunos (EV_YUNO_ALERT).
 *
 *          The table is a dict {key: row}, in memory. A row:
 *
 *              yuno_id     "" for the agent itself
 *              yuno        role^name
 *              kind        down, degraded or alert
 *              gobj        who said it, "" when it was the agent
 *              why         a short code
 *              id          what it is about, when `why` is not enough
 *              detail      a text
 *              since       epoch of its start
 *              until       epoch of its end, 0 while it lasts
 *              times       starts since the last email (a yuno that ends
 *                          again and again is one row)
 *              mailed      an email said its start
 *
 *          An alert that ended stays until an email says its end.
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
 *              Prototypes
 ***************************************************************/
/*
 *  An alert starts, or goes on (its why, id and detail are the new ones).
 *  `row` (owned) has the texts of above; since 0 is now.
 */
PUBLIC void node_alert_on(json_t *alerts, const char *key, json_t *row);

/*
 *  An alert ends. Nothing when there is none, or it ended already.
 */
PUBLIC void node_alert_off(json_t *alerts, const char *key);

/*
 *  Whether there is a start or an end that no email said.
 */
PUBLIC BOOL node_alerts_to_mail(json_t *alerts);

/*
 *  The email of what no email said: {"subject", "body"}, plain text, and
 *  "said", a copy {key: row} of the alerts that it says: the ones with no
 *  room are for the next email. Yunos with the same why and detail share a
 *  line. Yours.
 */
PUBLIC json_t *node_alerts_email(json_t *alerts, const char *node);

/*
 *  The email went: the alerts of its `said` (not owned) are mailed, and those
 *  that ended leave the table.
 */
PUBLIC void node_alerts_mailed(json_t *alerts, json_t *said);

/*
 *  That email did not go: its `said` (not owned) is to be mailed again.
 */
PUBLIC void node_alerts_not_mailed(json_t *alerts, json_t *said);

/*
 *  The alerts that ended leave the table (nobody gets an email of them).
 */
PUBLIC void node_alerts_drop_ended(json_t *alerts);

/*
 *  `max` alerts that ended at most wait for their email: the ones that ended
 *  first leave the table. Return how many left.
 */
PUBLIC int node_alerts_limit_ended(json_t *alerts, int max);

#ifdef __cplusplus
}
#endif
