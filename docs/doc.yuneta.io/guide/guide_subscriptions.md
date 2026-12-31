(guide-subscriptions)=
# Subscribing to the events of a yuno

A yuno publishes an event when something of it changes. Another yuno, or a page in
a browser, subscribes to that event and gets it at once. Nobody asks again and
again.

This guide says which events the yunos of the SDK publish, how to subscribe to
them, and how to see the subscriptions of a yuno that runs.

## In short

- You subscribe to a **service** of a yuno, by its name, and to an event that its
  gclass declares **public** (`EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT`).
- You subscribe from a **service** too. The event returns by its name.
- The gclass that subscribes declares the event as public, with an action for it.
- Put a `__filter__`, so that you get only what you need.
- When the link closes and opens again, the subscriptions go again by themselves.
  The events published in between do not come. Read the data again when the link
  opens.

```c
gobj_subscribe_event(
    gobj_find_service("central", TRUE),     // the C_IEVENT_CLI to the other yuno
    EV_TREEDB_NODE_UPDATED,
    json_pack("{s:s, s:{s:s}}",
        "__service__", "treedb_myapp",      // the service that publishes
        "__filter__", "topic_name", "devices"
    ),
    gobj                                    // a service of this yuno
);
```

## Event, alert, stats or command

| You want | Use | Example |
|---|---|---|
| To know at once that something changed | A subscription to an event | A page that shows the devices of a treedb |
| That a person looks at a yuno that has a problem | An [alert](#c_yuno_alerts). The agent and the control center show it | A certificate that expires |
| A number that moves all the time | The stats of the service, with [`publish-stats`](#c_yuno_publish_stats) | The messages per second of a gate |
| The state now, or to do something | A [command](#ipc-command-remote-yuno) | `list-yunos` |

An event says a change. It does not say the state from before you subscribed. So a
view subscribes first, and then asks for the state with a command. In that order no
change is lost between the two.

## What each yuno publishes

These are the public events of the SDK that another yuno can subscribe to:

| Service (gclass) | Event | What it carries | Permission |
|---|---|---|---|
| A treedb ([`C_NODE`](#gclass-c-node)) | `EV_TREEDB_NODE_CREATED`, `EV_TREEDB_NODE_UPDATED`, `EV_TREEDB_NODE_DELETED` | `treedb_name`, `topic_name`, `node` | `read` |
| A treedb ([`C_NODE`](#gclass-c-node)) | `EV_TREEDB_NODE_LINKED`, `EV_TREEDB_NODE_UNLINKED` | `treedb_name`, `hook_name`, `parent_topic_name`, `parent_id`, `child_topic_name`, `child_id` | `read` |
| A store ([`C_TRANGER`](#gclass-c-tranger)) | `EV_TRANGER_RECORD_ADDED` | `topic_name`, `key`, `rt_id`, `rowid`, `record` | `read` |
| The tasks ([`C_TASK_MANAGER`](#gclass-c-task-manager)) | `EV_TASK_CHANGED` | `task`: the whole record of the task | `__subscribe_event__` |
| `controlcenter` | `EV_PERMISSIONS_CHANGED` | Nothing. It says that it is time to ask `my-permissions` again | None |
| `controlcenter` | [`EV_NODE_ERRORS`](#controlcenter-node-errors) (7.45.0+) | `node_id`, `hostname`, `errors`, `more`: the warnings and errors of a node | `read-node-errors`, always |
| `logcenter` | [`EV_LOG_ERRORS`](#logcenter-log-errors) (7.45.0+) | `errors`, `more`: the warnings and errors that it receives | None |
| `agent`, `agent22` | `EV_PLAY_YUNO_ACK`, `EV_PAUSE_YUNO_ACK` | The yuno that played or paused | None |
| A console of the agent (`C_PTY`) | `EV_TTY_OPEN`, `EV_TTY_DATA`, `EV_TTY_CLOSE` | What the terminal writes | None. Only a root role reaches it |

The yuno asks the permission only when it sets `enable_subscription_authz`, but the one of `EV_NODE_ERRORS` always.
See [Who can subscribe](#subscriptions-who).

The two events of a link have no `topic_name`. Filter them by one of their own keys:

```c
json_pack("{s:s, s:{s:s}}",
    "__service__", "treedb_myapp",
    "__filter__", "child_topic_name", "devices"
)
```

A treedb with [`with_link_events`](#gclass-c-treedb) 0 does not publish them. It
publishes `EV_TREEDB_NODE_UPDATED` of the parent.

And where those services are:

| Yuno | Services with public events | How to get there |
|---|---|---|
| `yuneta_agent` | `agent`, `treedb_yuneta_agent`, `treedb_authzs` | `ws://127.0.0.1:1991`, and `wss://<node>:1993` |
| `yuneta_agent22` | `agent22`, `treedb_authzs` | By its control center |
| `controlcenter` | `controlcenter`, `treedb_controlcenter`, `treedb_authzs` | The port of its realm configuration, for example 1996 |
| `mqtt_broker` | `treedb_mqtt_broker`, `treedb_authzs` | The gate of its realm configuration |
| A yuno of yours | Its treedbs, its stores, and the services whose gclass declares public events | The gate that you give to it |

The service of `emailsender` publishes nothing: it takes `EV_SEND_EMAIL` and commands.
The service of `logcenter` publishes `EV_LOG_ERRORS` to the agent of its node, which subscribes to it.
To get the errors of the nodes in another yuno, subscribe to `EV_NODE_ERRORS` of the control center.
The services of `webstats`, `watchfs`, `sgateway`, `auth_bff`,
`archive_sender`, `archive_keeper` and `program_runner` publish nothing to another yuno.
Ask them with commands, by the agent of their node.

A yuno that keeps a store has a `C_TRANGER` service for it, and that service publishes
`EV_TRANGER_RECORD_ADDED` as any other. For example, `webstats`, `program_runner` and
`emailsender` have one, and the agent has one for the history of the stats. The command
`services` of `__yuno__` gives their names.

An MQTT client does not subscribe with this mechanism. It uses the SUBSCRIBE of its
protocol. See [`mqtt_broker`](../yunos/mqtt_broker.md).

## Subscribe from a yuno

1. Make the link to the other yuno. If that yuno is in the same node and it has the
   service in its `public_services`, name the service in your configuration. The
   agent then writes the link, with the name of the service
   ([how](#realms-ports-two-realms-one-node)):

   ```json
   {
       "yuno": {
           "required_services": ["db_devices"]
       }
   }
   ```

   If not, declare the link yourself. It is a
   [`C_IEVENT_CLI`](#gclass-c-ievent-cli), with a name of your own:

   ```json
   {
       "name": "central",
       "gclass": "C_IEVENT_CLI",
       "autostart": true,
       "kw": {
           "remote_yuno_role": "db_devices",
           "remote_yuno_service": "treedb_myapp",
           "jwt": "<the token of your user>"
       },
       "children": [
           {
               "name": "central_gate",
               "gclass": "C_IOGATE",
               "children": [
                   {
                       "name": "central",
                       "gclass": "C_CHANNEL",
                       "children": [
                           {
                               "name": "central",
                               "gclass": "C_WEBSOCKET",
                               "children": [
                                   {
                                       "name": "central",
                                       "gclass": "C_TCP",
                                       "kw": {
                                           "url": "wss://central.example.com:1812"
                                       }
                                   }
                               ]
                           }
                       ]
                   }
               ]
           }
       ]
   }
   ```

   `remote_yuno_service` is the service that your user enters by. With
   `127.0.0.1` in the url, no `jwt` is necessary by default
   ([the login by address](#yuno-auth-login-by-address)). To reach another
   service of that yuno, declare one more link, with that service in
   `remote_yuno_service`. A root user reaches all of them by one link.

   Do not name in `required_services` a service of another node. The agent looks
   for each one in its own node at each launch, and writes an ERROR in its log
   (*"required service NOT FOUND"*).

2. In your gclass, which is a service, declare the event as public and give it an
   action:

   ```c
   ev_action_t st_idle[] = {
       {EV_TREEDB_NODE_UPDATED,    ac_node_updated,    0},
       {0, 0, 0}
   };
   event_type_t event_types[] = {
       {EV_TREEDB_NODE_UPDATED,    EVF_PUBLIC_EVENT},
       {NULL, 0}
   };
   ```

   Without the flag, the link drops the event with a WARNING (*"event not public in
   its service, event dropped"*).

3. Subscribe one time, for example in `mt_play`. The link can be closed: the
   subscription goes when it opens.

   ```c
   gobj_subscribe_event(gobj_find_service("central", TRUE), EV_TREEDB_NODE_UPDATED,
       json_pack("{s:s, s:{s:s}}",
           "__service__", "treedb_myapp",
           "__filter__", "topic_name", "devices"
       ),
       gobj
   );
   ```

4. Read the event in the action. The `kw` is yours to release:

   ```c
   PRIVATE int ac_node_updated(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
   {
       json_t *node = kw_get_dict(gobj, kw, "node", 0, KW_REQUIRED);
       const char *id = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
       // …
       KW_DECREF(kw)
       return 0;
   }
   ```

5. In `mt_pause`, withdraw it with the same arguments, with
   [`gobj_unsubscribe_event()`](#gobj_unsubscribe_event).

To subscribe to a service of your own yuno, the call is the same, with the service in
the place of the link and with no `__service__`:

```c
gobj_subscribe_event(gobj_find_service("treedb_myapp", TRUE), EV_TREEDB_NODE_UPDATED,
    json_pack("{s:{s:s}}", "__filter__", "topic_name", "devices"),
    gobj
);
```

## Subscribe from a page

The same call, with the `C_IEVENT_CLI` of the page. The gobj that subscribes is a
service of the page:

```js
gobj_subscribe_event(gobj_remote_yuno, "EV_TREEDB_NODE_UPDATED",
    {
        __service__: "treedb_myapp",
        __filter__: {topic_name: "devices"}
    },
    gobj
);
```

Withdraw it with the same `kw` when the view closes:

```js
gobj_unsubscribe_event(gobj_remote_yuno, "EV_TREEDB_NODE_UPDATED",
    {
        __service__: "treedb_myapp",
        __filter__: {topic_name: "devices"}
    },
    gobj
);
```

The views of gobj-ui do it already: `C_YUI_TREEDB_TOPICS` and `C_YUI_TREEDB_GRAPH`
subscribe to the topics that they show.

## Follow a topic of a store

`EV_TRANGER_RECORD_ADDED` needs a feed. First open it with `open-rt` and an `rt_id`
of your own, and then filter by that `rt_id`:

```c
gobj_subscribe_event(gobj_remote, EV_TRANGER_RECORD_ADDED,
    json_pack("{s:s, s:{s:s}}",
        "__service__", "tranger_myapp",
        "__filter__", "rt_id", "tracks-of-my-view"
    ),
    gobj
);
json_t *jn_resp = gobj_command(gobj_remote, "open-rt",
    json_pack("{s:s, s:s, s:s, s:s}",
        "service", "tranger_myapp",     // of a command, with no underscores
        "rt_id", "tracks-of-my-view",
        "topic_name", "tracks",
        "key", "device-0001"
    ),
    gobj
);
JSON_DECREF(jn_resp)    // NULL when the command goes: the answer is EV_MT_COMMAND_ANSWER
```

Without the filter you get the records of the feeds of the other users too. Close the
feed with `close-rt`.

## From the command line

`ycommand` sends commands. It does not subscribe. To follow something from a
terminal:

| To follow | Command, on the node |
|---|---|
| The records of a topic of a store | `tr2list <store>/<topic> -l3 --follow` |
| The stats of a yuno | [`ystats -O logcenter -t 2`](#util-ystats) |
| The events of a yuno, for a short time | The trace `machine`, and the log of the yuno. See [Debugging a yuno](../../../yunos/c/yuno_agent/DEBUGGING.md) |

(subscriptions-who)=
## Who can subscribe

A peer that is in session can subscribe to a service that its roles reach. That is
the service of its identity card, and the ones of `required_services` where it has a
role. A root user reaches all of them.

A subscription asks no permission by default. So a user with any role in a treedb
gets each change of it. To ask the permission of the table above, set this in the
configuration of the yuno that publishes:

```json
{
    "yuno": {
        "enable_subscription_authz": true
    }
}
```

A refused subscription is a WARNING in the log of that yuno (*"No permission to
subscribe event"*), and the link stays open. The peer gets no answer. So when an
event does not come, look at that log first. The details are in
[`YUNO_AUTH.md`](../../../yunos/c/yuno_agent/YUNO_AUTH.md) §4.6, and what a peer can
put in a subscription is in [`C_IEVENT_SRV`](#gclass-c-ievent-srv).

## See the subscriptions of a yuno that runs

Who is subscribed to a service, and to what:

```bash
ycommand -c 'command-yuno id=<id> service=__yuno__ command=list-subscriptions gobj=treedb_myapp'
```

```
event                    publisher             subscriber             __service__  __filter__
======================== ===================== ====================== ============ ==========================
"EV_TREEDB_NODE_UPDATED" "C_NODE^treedb_myapp" "C_IEVENT_SRV^input-3" ""           {"topic_name": "devices"}
```

The subscriber of a peer is the `C_IEVENT_SRV` of its channel. An `event` with `null`
is a subscription to all the events.

| To see | Command of the service `__yuno__` |
|---|---|
| Who is subscribed to a gobj | `list-subscriptions gobj=<service>` |
| The same, with all that is below it | `list-subscriptions gobj=<service> tree=1` |
| What a gobj is subscribed to | `list-subscribings gobj=<service>` |
| Only one event | `list-subscriptions gobj=<service> event=EV_TREEDB_NODE_UPDATED` |
| The services of the yuno | `services` |
| The events of a gclass, with their flags | `view-gclass gclass_name=C_NODE` |

For the agent itself use `command-agent` in the place of `command-yuno id=<id>`:

```bash
ycommand -c 'command-agent service=__yuno__ command=list-subscriptions gobj=treedb_yuneta_agent'
```

Up to 7.44.5, `tree=1` gave the subscriptions of the whole yuno, and `view-gclass` did
not say that an event asks a permission (`EVF_AUTHZ_SUBSCRIBE`).

## Publish an event of your own

1. Declare it public, and say with `EVF_NO_WARN_SUBS` that it can have no subscriber:

   ```c
   event_type_t event_types[] = {
       {EV_DEVICE_LOST,    EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
       {NULL, 0}
   };
   ```

2. Publish it where the change occurs, with the keys that a `__filter__` can need at
   the top level:

   ```c
   gobj_publish_event(gobj, EV_DEVICE_LOST, json_pack("{s:s, s:s}",
       "device_id", id,
       "device_group", group
   ));
   ```

3. If its data asks a permission, add `EVF_AUTHZ_SUBSCRIBE`, and give the alias
   `__subscribe_event__` to the permission that reads the same data. The example is in
   [`YUNO_AUTH.md`](../../../yunos/c/yuno_agent/YUNO_AUTH.md) §4.6.

Do not publish for each record of a fast flow. Each subscriber costs one message per
publication. Publish the change of a state, and leave the numbers to the stats.
