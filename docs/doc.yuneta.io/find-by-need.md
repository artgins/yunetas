(find-by-need)=
# Find it by what you need

The other pages go by class, by yuno or by command. This one goes by what you want to do. Each entry has the
name to look for, the smallest example, and the page with the rest. Everything here is off until you
configure it, unless the entry says something else.

The examples write in the `global` of the configuration of a yuno. `tranger` is the name of its service of
the class [`C_TRANGER`](#gclass-c-tranger), and `<id>` is the id of the yuno, as `list-yunos` says it.

## Data

(need-retention)=
### Delete the old data by itself

*Retention, purge, a disk that fills.* `keep_days` of `C_TRANGER` deletes the files of a topic that are older
than some days (7.40.0+). It takes the place of a purge that your yuno does by itself:

```json
"tranger.keep_days": {"tracks": 90, "alarms": 365}
```

To keep whole years or months there is `keep_periods` (7.45.0+). Read its CAUTION first: the period is the one of
the files of the store, not of the configuration. With 7.48.1 or later, nothing is deleted when the two are different and
the files have a shorter period. See [`keep_days`](#c-tranger-keep-days) and
[`keep_periods`](#c-tranger-keep-periods).

### Move the old data to another machine in place of deleting it

*Archive, cold storage.* With an `archive_directory`, the files of `keep_days` go there, and the yuno `archive_sender` takes
them to another machine. See [`archive_sender`](yunos/archive_sender.md).

```json
"tranger.archive_directory": "/yuneta/store/archive"
```

### Have a copy of the data

*Backup, restore.* With `copy_directory` and `copy_at`, the yuno makes a copy of its store each night while it works (7.39.0+), and
another machine can keep it (7.41.0+). To see which stores of the node have none:

```bash
ycommand -c 'list-stores no_copy=1'
```

The page [What brings your data back](https://doc.yuneta.io/data-copies) shows what each copy is good for, and the
settings in order.

(need-standby)=
### Have a second machine ready to take the place of the first one

*Standby, failover, high availability, a reserve central.* A live replica follows a store one or two seconds
behind, in another machine (7.42.0+). `promote-replica` puts it in the place of the store. It is a decision of a
person: nothing promotes a replica by itself. What the first machine wrote in its last one or two seconds is
not in the replica, and the clients must go to the new machine. See
[the promotion](#archive-keeper-promotion).

The SDK does not move the clients by itself, because a link has one `url`. Two ways work: a name of DNS in the `url`, which you point to
the new machine (a client asks for the name again each time that it connects), or an IP address that moves between
the two machines. Give the name a short life in the DNS, for example one minute.

### Change the schema of a treedb that has data

*Migration, add a column, remove a column.* Change the columns, and raise the `topic_version` of the topic and the
`schema_version` of the treedb. Without the higher version, the store keeps its old columns and says nothing that stops you.
See [Add a new column to an existing topic](#treedb-add-column).

### Keep times in milliseconds

*`sf_t_ms`, `sf_tm_ms`.* A topic has its unit of time from the day that it is made, and it is not changed later. So decide it before
the first record. See [timeranger2](api/timeranger2/timeranger2.md).

### Add up by day or by month, in local time

*Aggregates, daily totals, billing periods.* The SDK does not make totals: your yuno makes them. To know where a local day or a local
month starts and ends, also on the days that change the clock, use [`get_days_range()`](#get_days_range) and
[`get_months_range()`](#get_months_range).

### Send the data to an SQL database for reports

Not today. The module `postgres` is in the SDK, and [it does not connect in this version](modules/postgres.md). Your
yuno can write the file or call the service that your database reads.

### Use less disk for the old data

*Compression.* The files of a topic older than some days are compressed, and they are read as always (7.36.0+). The
telemetry that was measured became 6 to 21 times smaller:

```json
"tranger.compress_after_days": {"tracks": 7}
```

Every program that reads the store must be of 7.36.0 or later. See [`compress_after_days`](#c-tranger-compress-after-days).

### Encrypt what is on the disk

*Encryption at rest.* A store with a file of keys writes each record encrypted (7.36.1+):

```json
"tranger.keys_file": "/yuneta/agent/keys/mydb.keys"
```

Start with [Three keys, and who can open each record](https://doc.yuneta.io/store-encryption), and continue with
[Encryption: where everything is set](encryption.md).

### Keep a photo or a document in a treedb

*Attachment, blob, file.* A column of the type `file` has the address of the file, and the store has the bytes. See
[The life of a file in a treedb](https://doc.yuneta.io/treedb-files) and [the `file` columns](#treedb-file-columns).

### Look for records by their key and their time

*Query, gaps, export.* [`tr2list`](utilities/tr2list.md) reads a topic from the command line, also while its yuno writes
it:

```bash
tr2list /yuneta/store/myapp/myapp/tracks --key=dev-17 --from-t='2 hours ago'
```

## Faults

(need-alerts)=
### Know that something fails

*Monitoring, alarms, notifications.* The agent knows the alerts of its node, and sends an email when each one starts
and when it is over (7.38.0+):

```bash
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=alert_to value=ops@example.com'
```

The page [When something fails, who tells you](https://doc.yuneta.io/who-tells-you) has each fault with its way and its time.
Every alert of the SDK is in [this table](#c_yuno_alerts).

### Get the alerts of a node that cannot send email

`alerts_to_controlcenter` of the agent sends them to the control center, and they go out from there (7.45.0+). See
[A node with no `emailsender`](#yuneta-agent-alerts-to-controlcenter).

(need-watchdog)=
### Notice a yuno that hangs

*Watchdog, blocked loop, freeze.* The process that launched the yuno looks at it, and logs an ERROR when its loop does not turn for
one minute. This is on by default (7.38.0+). To have it ended and launched again too:

```json
"yuno": {"timeout_loop_blocked": 60000, "restart_loop_blocked": true}
```

It goes in the section `yuno` of the configuration, not in `global`. See [A yuno whose loop is blocked](#entry-point-blocked-loop).

### Know why a yuno does not run

`check-yunos` gives a verdict for each yuno. When one does not run, it says how it ended and its last errors (7.44.0+).
See [Why a yuno does not run](#yuneta-agent-yuno-end).

```bash
ycommand -c 'check-yunos'
```

### Say from your own yuno that something is wrong

*Degraded, busy, custom alert.* Three events to the yuno (7.38.0+): `EV_YUNO_ALERT` for what a person has to look at,
`EV_YUNO_HEALTH` when it does only a part of its work, and `EV_YUNO_BUSY` when a stop now loses work. The agent does the
rest. See [what a yuno says of itself](#c_yuno_status).

### See the errors of all the nodes in one place

With `log_errors_to_controlcenter` in the agent of each node, the control center publishes the errors when they happen
(7.45.0+). See [The errors of the nodes](#controlcenter-node-errors). In one node, the summary of the day is in
[`logcenter`](#logcenter-summary-details).

### Keep the history of the processor, the memory and the counters

```bash
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=stats_history_period value=10000'
```

See [The history of the statistics](#yuneta-agent-stats-history) (7.40.0+).

## Messages

### Do not lose a message when the link falls

*Store and forward, offline.* [`C_QIOGATE`](#gclass-c-qiogate) is a gate with a queue on the disk. It takes the place of a
[`C_IOGATE`](#gclass-c-iogate), keeps each message until the other side acknowledges it, and sends it again when it does
not.

(need-duplicates)=
### Handle a message that arrives two times

*Duplicates, idempotency, exactly once.* A queue delivers each message **one time or more**. If the link closes after the other
side stored a message and before the ack arrived, the gate sends it again. The gate does not filter it, because it cannot
know. Who stores the messages does:

1. Store the message, and then acknowledge it. Never in the other order.
2. Before you store, compare something of the message itself with what you have. For a reading, the id of the device and
   its time are enough.

The number of messages that can come again is never more than `max_pending_acks`. See [`C_QIOGATE`](#gclass-c-qiogate).

### Answer a device only when its message is on the disk

The gate says it with the event `EV_QUEUE_SYNCED` (7.36.0+). Without it, a power cut can lose a message that the device already
forgot. See [When is a message in the disk?](#c-qiogate-synced)

### Know that a link with another yuno is lost

*Heartbeat, keepalive.* `timeout_link_lost` of `C_IEVENT_CLI` says an alert when the link has no session for that time
(7.40.0+). It takes the place of a heartbeat of your own:

```json
{
    "name": "central",
    "gclass": "C_IEVENT_CLI",
    "kw": {"url": "tcps://central.example.com:1800", "remote_yuno_role": "db_history", "remote_yuno_service": "db_history",
           "timeout_link_lost": 600000}
}
```

See [The alert of a link that is lost](#ievent-link-lost).

### Protect the yuno from a peer that does not read

*Backpressure.* `max_tx_bytes` of `C_TCP` limits the memory that a slow peer holds (7.40.0+). See
[Transport](api/gclass/transport.md).

(need-proxy)=
### Put a yuno behind nginx

*Reverse proxy, one host name, CORS.* Every connection comes then from `127.0.0.1`, and by default a peer of that address
**enters as the user `yuneta`, who is root, with no token**. Write this in each yuno that has a proxy before it:

```json
"Authz.trust_peer_ip": false
```

nginx must also pass the name that the browser wrote (`proxy_set_header Host $http_host`), because the yuno compares it with the
origin of the page. If the page has another host name, name its origin in `allowed_origins`. See
[A login by the peer's address, and a proxy](#authz-trust-peer-ip). The configuration of nginx that `doccenter` uses is
[a whole example](#doccenter-page).

### Let only my own machines connect

*Client certificate, mutual TLS, mTLS.* Give the listener the CA of your machines in `ssl_trusted_certificate`, and
`"ssl_verify_mode": "required"`. A peer with no certificate of that CA does not connect. See
[TLS](guide/guide_tls.md).

## Long work

### Run a job of hours, and not lose it in a restart

*Task queue, background job, workflow.* [`C_TASK_MANAGER`](#gclass-c-task-manager) keeps the record of each task in a store, lets a
client follow it and stop it, and resumes it when the yuno starts again (7.34.15+). It can run many tasks in batches, with a
limit of failures.

### Run an external program as a yuno

[`program_runner`](yunos/program_runner.md) installs the tool, launches it, and gives it the commands, the logs and the
start order of any yuno (7.34.31+).

## Deploy and operate

### Bring a new version, and go back

[A deploy, and the way back from each step](https://doc.yuneta.io/deploy-and-back) has the steps, one by one. The recipes are in
[Deploying yunos step by step](deploying-yunos.md).

### Change a value with no restart

*Live configuration, hot reload.* `write-attr` changes an attribute of a yuno that runs, and certificates, users and keys have a command each. What a
restart does with each one is in [Change a value without a restart](#dy-change-live).

```bash
ycommand -c 'command-yuno id=<id> service=__yuno__ command=write-attr gobj_name=logcenter attribute=min_free_disk value=15'
```

### Deploy in hundreds of nodes, in batches

*Fleet, rollout, canary.* The agent works in its own node. The [control center](yunos/controlcenter.md) sends its commands to
each node, and [`C_TASK_MANAGER`](#gclass-c-task-manager) can run the group in batches: some at the same time, and a stop when
too many fail. The order that we use is in [A new SDK in several nodes](#dy-several-nodes). The SDK has no command that does all of it alone.

### Know which box is which

*Identity, inventory, QR label.* The uuid of a node is made with its hardware, so it is the same after an installation
from zero. `ylabel` prints it on a label with a QR code. See [The label of a box](#box-label).

### Have the node go back by itself

If nobody confirms the deploy in its time, the agent goes back to the snap (7.44.5+):

```bash
ycommand -c 'deactivate-snap back_to=pre-upgrade confirm_within=300'
ycommand -c 'confirm-restart'
```

See [A restart that goes back by itself](#yuneta-agent-confirm-restart).

### Limit what each person can do in a node

*Roles, permissions, closed node.* With `enable_command_authz` in the agent, each user runs only the commands of their roles
(7.34.40+). See [A closed leaf](#yuneta-agent-closed-leaf), and [`can-execute`](#yuneta-agent-can-execute) to ask first.

### Build in one node, and install in the others

*Packages, CI, build server.* `agent22` of a source node builds the package, the projects and runs the tests. See
[`yuneta_agent22`](yunos/yuneta_agent22.md).

### Serve several customers from one node

*Multi-tenant.* Each one is a [realm](../../yunos/c/yuno_agent/REALMS.md), with its own yunos, configurations, stores and ports.

## Web

### Publish a web page or an application of the browser

The agent receives the files and keeps the version of before (7.34.48+):

```bash
yunetas publish-gui dist --fqdn app.example.com --node prod
yunetas rollback-gui --fqdn app.example.com --node prod
```

See [Publishing a SPA](#yuneta-agent-gui), and [the web server of the node](#yuneta-agent-webserver) to change its
configuration with no SSH.

### Make and renew the certificates

`info-certs` lists the certificates of the node, and `issue-cert` asks for a new one (7.34.48+). See
[the certificates of the node](#yuneta-agent-info-certs) and [Certificates](guide/guide_cert_management.md).

### Have a login for an application of the browser

[`auth_bff`](yunos/auth_bff.md) does the login with an identity provider, and no script of the page sees the token.
[The login, gobj by gobj](https://doc.yuneta.io/login-flow) shows it running.

Two limits to know before you choose the identity provider:

- **The form of your own page sends the password** (`/auth/login`), and the provider must allow it ("direct access grants"). If
  it does not, use `/auth/callback`: the user enters in the page of the provider, with PKCE. See
  [the two ways](guide/guide_oauth2_pkce_bff.md).
- **The public key of the provider is in the configuration** (`Authz.jwks`). The yuno does not read it from the provider, so when the
  provider changes its key, you change the configuration. See [The login keys](#authz-jwks).

### See who visits your web, and who attacks it

[`webstats`](yunos/webstats.md) reads the logs of nginx and sends a report each day. It starts with what needs attention.

### Give private documents to some people

[`doccenter`](yunos/doccenter.md) shows the documents of a private repository in a browser, by role, from an encrypted
store (7.48.0+). [A private document, from the repository to your screen](https://doc.yuneta.io/private-documents) shows who
can read what.

## Devices

### Talk to a device

| The device speaks | Look at |
|---|---|
| MQTT | [The MQTT module](modules/mqtt.md), and [`mqtt_broker`](yunos/mqtt_broker.md) |
| Modbus, by TCP or by a serial port | [Modbus](modules/modbus.md) |
| M-Bus, wired meters | [M-Bus](modules/mbus.md) |
| HTTP, websocket or TCP | [Protocol](api/gclass/protocol.md) |
| A serial port (RS-485, RS-232) | [`C_UART`](#gclass-c-uart), below the protocol |
| A protocol of its own | [GClass](guide/guide_gclass.md), and the template `gclass_child` of [`yuno-skeleton`](utilities/yuno-skeleton.md) |

Pulse counters, IEC 60870-5-104 and LoRaWAN are not in the SDK. Write them as a protocol of its own.

### Test a yuno with no node and no device

*Simulator, development, replay.* A yuno is a program: run its binary by hand with its configuration, with no agent. To
give it messages, [`emu_device`](utilities/emu_device.md) sends again the ones that a store recorded, at the speed that you
want:

```bash
./my_yuno --config-file=my_yuno.json --global-trace=machine
```

For a test that runs each time that you build, take one of [the test suite](test_suite.md) as a model.

### Run a yuno in an ESP32

[The ESP32 port](esp32.md) has the runtime for the chip, and [`sonda`](esp32-sonda.md) is a complete yuno to copy.
