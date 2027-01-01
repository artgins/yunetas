(yuno-emailsender)=
# `emailsender`

E-mail sending yuno. It speaks native **SMTPS** (implicit TLS, RFC 8314) and
queues outgoing messages with TimeRanger2 persistence so they survive transient
SMTP outages and yuno restarts. Builds fully static since 7.4.3.

## Architecture

```
C_EMAILSENDER          <- queueing, retry, dead-letter, MIME encoding
    > C_SMTP_SESSION   <- SMTP client FSM (banner/EHLO/AUTH/MAIL/RCPT/DATA)
        > C_TCP        <- smtps://host:465 (implicit TLS from byte zero)
```

- `C_EMAILSENDER` owns two persistent queues on TimeRanger2: `emails_queue`
  (pending) and `emails_failed` (dead-letter). It builds the full RFC 5322 /
  MIME message ([`mime_encoder.c`](https://github.com/artgins/yunetas/blob/7.47.0/yunos/c/emailsender/src/mime_encoder.c)) and drives the send/retry loop.
- `C_SMTP_SESSION` implements the line-based SMTP client as an FSM. It uses
  **AUTH PLAIN**. **STARTTLS is not implemented** (the transport is TLS from the
  first byte via the `smtps://` C_TCP bottom). EHLO advertises the local
  hostname. An idle session closed by the server (SMTP 421 — OVH does this
  aggressively) is treated as a graceful close. The session connects only
  when it has a message to send: its C_TCP never connects by itself, neither
  when it starts (`connect_on_start` false) nor after a close.

## Configuration

Effective config is the usual merge of `main.c` fixed/variable config with the
external JSON. Inspect it at runtime with
`ycommand command-yuno id=<id> service=__yuno__ command=view-config`.

| Attribute | Default | Purpose |
|-----------|---------|---------|
| `url` | `""` | SMTP server, for example `smtps://ssl0.ovh.net:465`. Empty: the emails are queued, not sent |
| `from` | `""` | Default envelope/From address. Empty: the emails are queued, not sent |
| `from_beautiful` | `""` | Optional display name for the From header |
| `username` / `password` | `""` | AUTH PLAIN credentials. Empty: the emails are queued, not sent. Set them with `set-email-user` |
| `max_retries` | `4` | Max total send attempts before dead-lettering |
| `timeout_retry` | `2000` | ms before the connection that follows a failed session or connection. It doubles per failure in a row |
| `timeout_retry_max` | `600000` | Cap of that doubling (ms) |
| `timeout_failing_alarm` | `3600000` | ms that a failing server can keep emails waiting before it is an ERROR (said again at most once per this period). `0`: never |
| `timeout_response` | `30000` | ms the server has to answer each command |
| `timeout_inactivity` | `30000` | ms of silence after which the idle SMTP connection is closed. The next email opens it again |
| `disable_alarm_emails` | `false` | Drop "ALERT Queuing" alarm emails |
| `on_critical_error` | `0` | What the yuno does when the store of its queues does not open. `0`: it goes on, `degraded`. `2`: it exits with code 0 |
| `attachments_dir` | `""` | Directory the `attachment` of an email must be in, or below it. Empty: any file the yuno can read. See [Attachments](#emailsender-attachments) |
| `auth_requires_tls` | `false` | `true`: the credentials are sent only over TLS (`smtps://`). See [Credentials and TLS](#emailsender-auth-tls) |
| `tranger_path` / `tranger_database` | | TimeRanger2 store location |
| `keys_file` | `""` | Encryption at rest of the two queues (7.46.0+). Empty: plain queues. See [Encrypted queues](#emailsender-keys-file) |
| `topic_emails_queue` | `emails_queue` | Pending-queue topic |
| `topic_emails_failed` | `emails_failed` | Dead-letter topic |
| `backup_queue_size` | `1000000` | It has no effect: the yuno makes no backup of its queues |

`url`, `from`, `username` and `password` are persistent attributes: set them at
runtime with the `set-email-user` / `set-url-from` commands (below) and they are
saved to the yuno's persistent-attrs store and reloaded on restart, over the
config values. This is the canonical way to provision the SMTP credentials: a
batch config leaves `username` and `password` blank, and they are set once with
`set-email-user`.

The `password` is in clear in that file, which only the user of the yuno can read. To encrypt it, give the yuno a file of keys (7.46.0+), as in
[The secrets that a yuno saves](#encryption-secrets):

```json
"yuno": {
    "persistent_attrs_keys_file": "/yuneta/agent/keys/secrets.keys"
}
```

If the password cannot be saved, `set-email-user` answers `-1` and says that the account is in use but not saved (7.46.0+). Up to 7.45.0 it answered `0`,
and only the log had the error.

(emailsender-account)=
### An account that is not complete

The account is complete with the four values: `url`, `from`, `username` and
`password`. While one of them is empty, the yuno plays, opens its port, and takes
and queues the emails. It sends none. It logs one ERROR (*"SMTP account not
complete: emails are queued, NOT sent. Set it with the set-email-user
command"*), whose field `missing` names the empty values. The yuno is
[`degraded`](#c_yuno_status), and `check-yunos` says it (7.42.4+):

```json
{
    "verdict": "degraded",
    "health": "degraded",
    "health_why": "account_not_complete",
    "health_detail": "the emails are queued, NOT sent: the account of the SMTP server has no username, password"
}
```

Set what is missing. The command applies at once, with no restart, no pause and
no play. The session starts, and the queue is sent with the emails that waited:

```bash
ycommand -c 'command-yuno id=<id> service=emailsender command=set-email-user username=no-reply@example.com password=<password>'
```

A yuno deployed with nothing of its account takes the four values in one
command:

```bash
ycommand -c 'command-yuno id=<id> service=emailsender command=set-email-user username=no-reply@example.com password=<password> url=smtps://smtp.example.com:465 from=no-reply@example.com'
```

When a value is still empty after the command, its answer names it: *"The emails
are NOT sent yet, the account has no from"*. In a paused yuno the answer says
that the account is used at its next play.

Up to 7.42.3, `url` and `from` were required attributes. Without one of them the
service did not start. It opened no port and no queue, the emails of the other
yunos were lost, and the agent said that the yuno played and was `ok`. After
`set-email-user`, a pause and a play were necessary.

The emailsender hands `timeout_retry`, `timeout_retry_max`,
`timeout_failing_alarm` and `timeout_response` to its `C_SMTP_SESSION`, which
does the pacing and the per-command watchdog.

```{note}
`only_test`, `add_test` and `test_email` attributes exist but are **not wired**
to any logic in the current code. Setting them has no effect.
```

(emailsender-keys-file)=
### Encrypted queues

With `keys_file` the emails that wait and the failed ones are encrypted in the disk (7.46.0+). Make the keys
with the agent (`create-store-key name=emails`), and put their path in the configuration of the yuno:

```json
"global": {
    "C_EMAILSENDER.keys_file": "/yuneta/agent/keys/emails.keys"
}
```

Use the name of the class there. Other parts of the yuno have the name `emailsender` too, and they do not have
this setting.

- When the file is not there, the queues do not open. The yuno takes no email and sends none, and it is
  [`degraded`](#c_yuno_status) with the cause `queues_not_open`. Put the file back, then pause the yuno and play it.
  The queues do not open either when [another process has their store](#emailsender-other-process).
- After a rotation, send `reload-keys` to the service `gobj_tranger_emailsender`.
- `username` and `password` are persistent attributes, not records, so `keys_file` does not encrypt them. The password has
  [a setting of its own](#encryption-secrets).

(emailsender-not-read)=
### An email that cannot be read

The bytes of an email in the queue can be damaged, or its key can be one that the file of keys does not have. The yuno leaves that email aside and sends the
next one. It says it one time in each play, in the log. The email stays in the queue: when its keys are back, the next play
sends it. `skip-email` does not move it: it takes the next email that can be read. `list-queues` shows it too:

```json
{"error": "This email cannot be read", "rowid": 1}
```

Up to 7.45.0 the yuno moved it to `emails_failed`, which cannot read it either, and the email was lost.

(emailsender-not-moved)=
### An email that cannot go to the failed queue

An email leaves `emails_queue` only when it is sent, or when its copy is in `emails_failed` (7.46.0+). The copy can fail: the
disk is full, or `emails_failed` is not open. Then the email stays in `emails_queue`, and the log has an ERROR with the `cause`:

```json
{
    "msg": "email NOT moved to the failed queue: it waits in its queue until the next play",
    "cause": "the failed queue is not open",
    "rowid": 1
}
```

The yuno sends the next emails, and it does not try that one again until the next play. While the yuno plays, `skip-email` takes the next email, and not
this one. In a pause, `skip-email` takes this one, and it answers `-1` if the copy fails again.

When `emails_queue` opens and `emails_failed` does not, the yuno sends its emails, and it is [`degraded`](#c_yuno_status) with
the cause `failed_queue_not_open`. Repair what the log says, then pause the yuno and play it.

Up to 7.45.0 that email left `emails_queue` without its copy, and it was lost.

(emailsender-other-process)=
### The store of the queues is open in another process

Only one process writes in a store. If another `emailsender` with the same `tranger_path` has it open when the yuno plays, the queues do not
open (7.46.0+). For example, the process before this one did not end yet. The yuno takes no email and sends none. It is
[`degraded`](#c_yuno_status) with the cause `queues_not_open`, and the log has this ERROR:

```json
{
    "msg": "Another process has the store of the emails open: the queues are not opened",
    "path": "/yuneta/store/queues/emailsender",
    "database": "emailsender"
}
```

Each email that it refuses is an ERROR too, *"Email NOT queued: the queues are not open"*. With `on_critical_error` `2` the yuno exits
instead.

Stop the other process, then pause the yuno and play it:

```bash
ps aux | grep emailsender
ycommand -c 'pause-yuno id=<id>'
ycommand -c 'play-yuno id=<id>'
```

Up to 7.45.0 the queues opened. The yuno sent the emails that waited, but it did not take them out of the store. Each play sent them again.

## Commands

| Command | Parameters | Description |
|---------|------------|-------------|
| `send-email` | `to`, `subject`, `body`, `reply-to`, `attachment`, `inline_file_id`, `is_html` | Enqueue an email. `to`/`cc`/`bcc` accept comma- **or** semicolon-separated lists. Recipients are deduplicated. An `attachment` that cannot be read, or is not in `attachments_dir`, is refused: the command answers `-1` and queues nothing (up to 7.33.0 it queued the email without the attachment and answered `0`). It answers `-1` too when the email is not queued, for example because the yuno does not play and its queue is closed (up to 7.37.2 it answered `0`, and the email was lost). |
| `list-queues` | — | Dump the messages in `emails_queue` and `emails_failed` with totals. Works while paused (queues are opened temporarily). One that cannot be read [is in the list too](#emailsender-not-read). It answers `-1` when a queue is not open (7.46.0+, before it said that there were 0 emails). |
| `remove-emails-failed` | — | Purge the `emails_failed` dead-letter queue. Works while paused. It answers `-1` when that queue is not open. |
| `skip-email` | — | Move the email at the head of `emails_queue` (the one being tried, which every other waits behind) to `emails_failed` at once, with a WARNING. It answers with its `to` and `subject`. Works while paused, and while the email is in its mail transaction: the SMTP session is stopped and the next email goes on a new connection. Example: `ycommand -c 'command-yuno id=<id> service=emailsender command=skip-email'` |
| `set-email-user` | `username`, `password`, `url`, `from` | Set the AUTH PLAIN credentials (required) and optionally the SMTP url / default From. All saved as persistent attrs. When the account is [complete](#emailsender-account), the queue is sent at once. |
| `set-url-from` | `url`, `from` | Set the SMTP url, the default From, or both, and save them as persistent attrs (at least one required). When the account is [complete](#emailsender-account), the queue is sent at once. |
| `enable-alarm-emails` | — | Re-enable alarm emails, and save it. It answers `-1` when it is not saved (7.46.0+) |
| `disable-alarm-emails` | — | Suppress "ALERT Queuing" alarm emails, and save it. It answers `-1` when it is not saved (7.46.0+) |
| `help` | `cmd`, `level` | Command help |

`set-email-user`, `set-url-from`, `skip-email`, `remove-emails-failed`,
`disable-alarm-emails` and `enable-alarm-emails` are tagged `SDF_AUTHZ_X`:
they require the `__execute_command__` permission when the per-command authz
gate is enabled (the last four move or remove emails, or silence the alarms,
and up to 7.25.21 they had no tag). `send-email`, `list-queues` and `help` stay
open.

Other yunos send mail by publishing `EV_SEND_EMAIL` to the `emailsender`
service (for example `logcenter`'s summary report).

(emailsender-attachments)=
### Attachments

`attachment` is a path of the host where the `emailsender` runs. The yuno
reads that file and sends it to the recipients of the same email. So whoever
can send `EV_SEND_EMAIL` or `send-email` to the service (any peer that
`C_AUTHZ` lets into it) can ask for any file that the user `yuneta` can
read, and choose who gets it. No yuno of the SDK sends an attachment.

Two rules, checked when the email is sent (the queue is persistent, so a
check at the time it was queued is not enough):

- The attachment must be a **regular file**, always. The file is opened
  without blocking. A FIFO, a device or a directory is refused with a WARNING
  (*"attachment is not a regular file, refused"*) and the email goes to
  `emails_failed`. Up to 7.33.0 a FIFO with no writer held the yuno for ever.
- With `attachments_dir` set, the file must be **in that directory or below
  it**. Both paths are resolved first, so a symlink or a `..` that leads
  outside is outside. Any other path is refused with a WARNING (*"attachment
  not in attachments_dir, refused"*) and the email goes to `emails_failed`.

`attachments_dir` is empty by default, and then any path goes, as up to
7.33.0: **the yuno sends any file it can read until you set it.** Set it in
the `kw` of the service, in the batch config of the yuno:

```json
"kw": {
    "attachments_dir": "/yuneta/store/emailsender/attachments"
}
```

```bash
ycommand -c 'command-yuno id=<id> service=emailsender command=send-email to=me@example.com subject=report body=attached attachment=/yuneta/store/emailsender/attachments/report.pdf'
# -> "Email enqueue to 'me@example.com'."
ycommand -c 'command-yuno id=<id> service=emailsender command=send-email to=me@example.com subject=x body=x attachment=/etc/passwd'
# -> result -1: "Attachment refused, email NOT queued: it is not in attachments_dir."
```

(emailsender-auth-tls)=
### Credentials and TLS

`AUTH PLAIN` is the password in base64. The scheme of `url` gives the
transport: `smtps://` is TLS from the first byte, and `tcp://` (or `smtp://`,
which C_TCP takes as plain TCP) has no TLS. STARTTLS is not implemented.

- By default the credentials are sent over the transport that the url gives,
  as up to 7.33.0. When that transport has no TLS and the server is another
  host, the session logs one WARNING at each start (*"SMTP credentials sent
  WITHOUT TLS to another host: use a smtps:// url"*). A server in this host
  (`tcp://127.0.0.1:25`, a local relay) gets no WARNING: nothing leaves the
  machine.
- With `auth_requires_tls` the session sends no credentials over a transport
  without TLS, whatever the host. It logs an ERROR (*"SMTP credentials NOT
  sent: the transport has no TLS and auth_requires_tls is set"*) and ends
  the session as a failure of the handshake: the emails wait in their queue,
  no retry is spent, and the next connection is paced.

```json
"kw": {
    "auth_requires_tls": true
}
```

**Until `auth_requires_tls` is set, a url without TLS sends the password in
clear.** It is not the default because with it a deployment that relays
through a mail server of its own network with `tcp://` stops sending.

## Delivery semantics

```{figure} ../_static/emailsender_flow.svg
:alt: send-email enqueues to the persistent emails_queue; a message is dispatched only while the SMTP session is connected and authenticated. Success removes it; a transient NACK retries up to max_retries while it stays at the head; a link outage keeps it queued; exhausted or permanently-undeliverable messages move to emails_failed, which is not retried.
:width: 100%

A queued message stays at the head until it is **sent** or its attempts are
**exhausted**; a transient failure retries, a link outage just waits, and only
exhaustion or a permanent error moves it to the `emails_failed` dead-letter.
```

Outgoing messages are held in the persistent `emails_queue` and are never
dropped while waiting:

- A message is only dispatched while the SMTP session is connected and
  authenticated. If the server is down or the URL is wrong, the message stays
  at the head of the queue, and the session tries again, paced (see
  [Pacing](#emailsender-pacing)). Delivery resumes once the server is back.
  Nothing is dead-lettered, and no retry is spent, because the server cannot
  be reached or fails before the mail transaction.
- **Rejected credentials stop the yuno instead.** When the server refuses the
  `AUTH PLAIN`, the emailsender logs one ERROR (*"SMTP credentials rejected:
  exiting, NOT relaunched"*, with the reply `code`, `url` and `username`) and
  exits with code 0, so neither the watcher nor the agent relaunches it. If the yuno tries again,
  the retry only repeats the refusal, and a mail provider bans the address that keeps
  failing its AUTH: OVH did, for its whole mail cluster. The in-flight message
  stays at the head of `emails_queue`, without spending a retry. Fix the
  credentials (`set-email-user`, or the config) and run the yuno again:

  ```bash
  ycommand -c 'command-yuno id=<id> service=emailsender command=set-email-user username=<user> password=<password>'
  ycommand -c 'run-yuno id=<id>'
  ```

  The agent runs enabled yunos again when it restarts and on
  `deactivate-snap`, so with the credentials still wrong each of those costs
  exactly one more attempt, never a loop.

  A `334` to `AUTH PLAIN` (the server wants the response on a line of its
  own, RFC 4954) is answered once with the same credentials. A second `334`
  stops the yuno the same way (*"SMTP server does not take AUTH PLAIN"*). So
  does a `5xx` to the greeting or to EHLO (*"SMTP server refuses this client"*,
  a provider that blocked the address): no credentials are sent, and if the yuno
  tries again, every attempt is refused.
- The body is persisted as part of the queued message (a string), so it
  survives both retries and a yuno restart.
- A pause (or the stop of the yuno) with a message in flight leaves it at the
  head of `emails_queue` without spending a retry. The next play sends the
  queue again, also when it comes right after the pause.
- **Delivery is at least once, not exactly once.** A message is done only
  when the server answers `250` to the final `.` of its DATA. If that answer
  does not reach the session (the connection is lost after the `.` was
  sent, the `250` does not come within `timeout_response`, the reply line is
  malformed, or the yuno is paused, stopped or killed in that instant), it is
  possible that the server took the message, and the emailsender cannot know. The
  message stays at the head of the queue and is sent again, so **the
  recipient can get it twice** (RFC 1047, *Duplicate messages and SMTP*). A
  pause, a stop or a kill spends no retry. The others spend one, and when it
  was the last one the message goes to `emails_failed` though it was possibly
  delivered.
- A message stays at the head of the queue until it is either sent or its
  attempts are exhausted. A transient send failure (server NACK, connection
  dropped mid-send) is retried up to `max_retries` total attempts.
- When `max_retries` is exhausted — or the message is permanently undeliverable
  (missing recipient, un-encodable body, a `5xx` to every recipient, to DATA
  or to its end) — it is moved to `emails_failed` and
  removed from the main queue. **The dead-letter queue is not retried
  automatically.**

Every outcome is logged: a warning per retry, an error when a message is moved
to the dead-letter queue, and an info line on success.

(emailsender-pacing)=
### Pacing

No failure is retried at once. After a failed session or connection -- a
`4xx` to the login or to the message, the default sender refused at MAIL
FROM, a `4xx` or `421` to the end of DATA (a rate limit, a
greylist), a reply that never comes, a malformed reply, a server that closes
the connection by itself, a connection that is refused, times out, or whose
TCP connect or TLS handshake does not end within `timeout_response` -- the
next connection waits `timeout_retry` ms, twice as long after each further
failure in a row, up to `timeout_retry_max`. An email queued during the wait
waits for it too, and so does a pause and a play. A session that ends with no
failure (a message delivered, an idle session closed) starts the doubling
again, and a message waiting then connects as soon as the transport is down.
Nothing connects with nothing to send, not even at the start: the transport
never connects by itself. A url changed (`set-url-from` and a pause and a
play) starts the pacing afresh. `timeout_retry` and `timeout_response` below
1000 ms, and `timeout_retry_max` below `timeout_retry`, are refused with an
ERROR and the default taken.

A message the server refuses with a `5xx` (every RCPT TO, DATA or the end of
DATA: `550 5.1.1` no such user, `554` content refused) is the message's
fault, not the server's. It goes to `emails_failed`, tried once, and the
session goes on: it sends `RSET` and the next message goes on the same
connection at once (a server that refuses `RSET` is told `QUIT`, and the next
connection waits `timeout_retry`). No paced delay, no *"SMTP server
failing"* -- for the first two refusals in a row. From the third refusal with
no delivery between them, the server is refusing every message (a blocked
account, a quota): each refusal still sends its message to the failed queue,
but drops the session as a failure, the next message waits the paced delay,
and the run is said once (*"SMTP server refused the last messages in a row:
each goes to the failed queue, the next ones are paced"*, with
`refused_in_row`), with no ERROR of `timeout_failing_alarm`: the emails are
not stuck. Every refusal counts, a bad address and a sender of the message's
own included, so a queue refused one by one never gets a login per message.
A good email behind such a run waits the paced delay until the next
delivery. A batch of refused messages costs one attempt each, at the paced
rate.

A `5xx` to one recipient of several refuses that recipient only: the message
goes to the others, each refused one a WARNING, and the *"email sent"* line
says who got it -- `to` and `cc` hold the accepted addresses, `refused` the
refused ones, the bcc only as counts (`bcc_count`, `refused_bcc_count`).

A refused sender (MAIL FROM): the reply decides, not the `from` -- most
producers set a `from` of their own, and an account block answers them all
alike. It is the MESSAGE's only when its sender is its own (not the
configured default, compared ignoring case) and the reply is about the form
or the existence of that address: a `501`, a `5.1.7` status, or a `5.1.8` /
`553` whose text says the domain or the address does not exist (`553 5.1.8
<a@b>: Sender address rejected: Domain not found`). Then it goes to the
failed queue once, with a WARNING naming the `from`, and the session goes on.
Everything else is the account's, quoted or not -- Postfix quotes the address
in every sender reject: any `5.7.x` (a quota, `554 5.7.1 <a@b>: Sender address
rejected: Access denied`), a `5.1.8` that does not say the address does not
exist (`550 5.1.8 Access denied, bad outbound sender`), a `4xx`, the default
sender. It is paced like a failure and charged to the message as a retry, so
at most one email goes to the failed queue per `max_retries` cycle, the queue
moves on, and a head stuck past `timeout_failing_alarm` raises the ERROR.
Every attempt refused resolves the message or spends a retry. To move the
email at the head of the queue to the failed queue at once:

```bash
ycommand -c 'command-yuno id=<id> service=emailsender command=skip-email'
```

Providers ban the addresses that hammer them (OVH did, for its whole mail
cluster), so this is a hard rule, not a tuning knob: whatever the server
answers, connection after connection, the yuno never logs in faster than
the paced delay -- refused logins and refused clients stop it, and refused
messages cost one attempt each.

A failing server is said, while an email waits: a WARNING at the first
failure (*"SMTP server failing: emails wait, the retries are paced"*, with
its `cause`, a refused connection included), an ERROR once it has failed for
`timeout_failing_alarm` (1 h by default) and again at most once per that
period, and an INFO when it ends -- at the first delivery (*"SMTP server works
again"*), or, for a streak of connections and handshakes only, at the next
handshake that works (*"SMTP server answers again"*). A session closed with
no failure ends a streak too. To be told after 15 minutes instead:

```json
"kw": {
    "timeout_failing_alarm": 900000
}
```

A message spends one of its `max_retries` only when it fails in its own
transaction (its first RCPT TO onwards), or when the default sender is
refused at MAIL FROM. A failure before -- the connection, the greeting,
EHLO, a transient AUTH (`454`) -- spends none: the server never saw the message, and it waits, paced, for as long as
the outage lasts.

The wait after the k-th failure in a row is `timeout_retry` × 2^(k-1), capped
at `timeout_retry_max`: with the defaults 2, 4, 8, 16, 32, 64, 128, 256 and
512 s, then 600 s after every further failure. Every failure of the session
counts, of any message and of any kind, one that spends no retry too. A
message refused with a `5xx` counts nothing for the first two in a row, and
a step each from the third on.
The count
starts again only after a delivery, or after a session that ends with no
failure (an idle session closed). Moving a message to `emails_failed` does
not reset it. So with the defaults (`max_retries` 4), against a server that
answers every message with a `4xx`:

| Message | Wait before its first attempt | Waits between its four attempts |
|---------|-------------------------------|---------------------------------|
| the first after a delivery or a start | none | 2 + 4 + 8 = 14 s |
| the second | 16 s | 32 + 64 + 128 = 224 s |
| the third | 256 s | 512 + 600 + 600 = 1712 s (28.5 min) |
| the fourth and later | 600 s | 3 × 600 = 1800 s (30 min) |

The connection and the session of each attempt add their own time. A batch
config for a provider known to refuse messages for long raises `max_retries`:
with `max_retries: 10` the waits of the first message add up to 1022 s (about
17 minutes), and those of a message later in the same streak to 9 × 600 s
(90 minutes):

```json
"kw": {
    "max_retries": 10,
    "timeout_retry": 2000,
    "timeout_retry_max": 600000
}
```

## Debugging

Trace levels (enable with
`ycommand command-yuno id=<id> service=__yuno__ command=set-gclass-trace gclass=<G> set=1 level=<L>`):

| GClass | Level | Shows |
|--------|-------|-------|
| `C_EMAILSENDER` | `messages` | The MIME message dispatched to the SMTP child |
| `C_SMTP_SESSION` | `smtp` | SMTP FSM phases — commands sent (`>>>`) and reply codes (`<<<`) |
| `C_SMTP_SESSION` | `traffic` | Raw bytes in/out (hex dump) |
