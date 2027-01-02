(yuno-webstats)=
# `webstats`

Reads the logs of the node's web server (nginx), makes a daily
report of who used the sites and what went wrong, and mails it through
[`emailsender`](#yuno-emailsender).

One yuno per node. Each node reports on its own logs and sends its own mail.

A sealed node has no SSH, so a tool you must log in to run is a task that stops
working the day the node is sealed. This one runs inside the node and sends the
answer out.

**Full design:** [`yunos/c/webstats/README.md`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/webstats/README.md)

## Architecture

```
C_WEBSTATS
    C_TIMER         <- the daily schedule
    C_TIMER         <- the time one whois lookup may take
    C_LOG_READER    <- one per file being read (created, used, destroyed)
    C_PROT_HTTP_CL  <- one per whois lookup (created, used, destroyed)
        C_TCP
```

A run goes `ST_IDLE` → `ST_READING` → `ST_LOOKING_UP` → `ST_REPORTING` →
`ST_IDLE`. `ST_LOOKING_UP` is skipped when there is nothing to look up.

`C_LOG_READER` turns one file into events (`EV_LOG_LINES`, `EV_LOG_EOF`,
`EV_LOG_ERROR`) and knows nothing about nginx.

The two continuations of a run are not timers. A file ends inside the reader's
own publish stack, so the reader cannot be destroyed there, and the work has to
cross a cycle of the loop: `C_WEBSTATS` posts `EV_NEXT_FILE` to itself and the
reader posts `EV_READ_CHUNK` to itself, with
[`gobj_post_event()`](../api/gobj/events_state.md#gobj_post_event). The only
timer left is the schedule, which measures a real time. `C_WEBSTATS` parses the lines,
keeps the counters, writes the daily record and hands the mail over.

## The line sets the day, not the file

The yuno keeps **no read offset** and does not hook into `logrotate`. To report
day D it reads `access.log` and `access.log.1` and keeps the lines whose own
`[$time_local]` falls inside that day.

So it is idempotent (`report-day` can be run again), it survives being down for
a day, and it does not care when `logrotate.timer` fires.

The stamp of an access line is the field just before the request, not the
first `[` of the line: `$remote_user` comes before it, and the visitor writes
it. A scanner that sends the Basic user `[` gets this line:
`198.51.100.7 - [ [05/Aug/2026:10:00:08 +0200] "GET /.env HTTP/1.1" ...`. Up to
7.32.13 such a line was of no day, and the scanner's probes were not in the
report.

The reader skips a line longer than 256 KB, and repairs a line that is not
UTF-8 (each byte that is not part of a character becomes U+FFFD). One request
makes either kind: long headers give an access line of 100 KB to 120 KB, and a
probe for `/%C0%AE` writes the bytes `C0 AE` into the error log. Each file of
the record counts them (`"too_long": 2, "not_utf8": 1` in `sources`), and the
yuno logs one warning for the whole run. The lines after a long line are read.
Up to 7.32.13 the reader skipped a line longer than 64 KB, so a scanner that
padded its headers was out of the probes, the clients and the 404. A long
line also overflowed the buffer of the reader (three errors in the log), and
the lines after it in the same chunk of 256 KB were lost. A line that is not
UTF-8 was dropped with no word.

## What it measures

**Visitors** lead the report. A visitor is an address that asked for a piece of
the page (`.js` or `.css`) **and got it** (2xx), and whose user agent carries no
mark of a crawler or of a headless browser (`HeadlessChrome`, a program such as
a test run). A headless Firefox sends the user agent of a Firefox, so the QA
drivers of the SDK and of its applications add the mark `Playwright` at the end
of the user agent of the browser that they drive
(`... Gecko/20100101 Firefox/142.0 Playwright`), and `bot_agents` holds that
mark. A request of ours is no visitor and no client. The yuno knows ours by
the user agent of a yuno (`yuneta-<version>`), by the addresses of its own
node, by a loopback, link-local or private address, and by
`internal_networks`. So a fleet needs no list of its nodes. The mail tells how
many requests came from our yunos, because anybody can write that user agent.
Up to 7.32.13 a QA run and an address of ours were visitors. A browser
fetches the page and its sub-resources. A scanner
wearing a browser user agent asks for one URL and leaves. Measured on one node
on 2026-08-06: 1346 addresses claimed to be a browser and 71 ever fetched a
script. A vhost that turns its log off for `/assets/` hides most pieces of a
page from this count.

**New visitors** are the ones whose fingerprint appears in none of the last
`new_visitor_days` stored days. The record keeps fingerprints, never addresses.

Also: totals and status classes, per hour, per vhost, the top paths / 404s /
clients / agents / referrers, every 5xx whole, probes (counted, never banned —
that is `fail2ban`'s job), a latency histogram, and the error log grouped by
signature. Only a line at `[warn]` or above is an error: the `[notice]` that
each `nginx -s reload` writes is not. Nor is the `[warn]` that nginx writes when it
does not run as root and ignores the `user` directive.

A signature (at most 511 bytes) and its sample (the first 512 bytes of the
line) are cut between two characters, never inside one. nginx does not escape
the error log, so a request for `/x%E2%82%AC…` writes the path `/x€…` there.
The mail cuts a long string the same way. Up to 7.32.13, such a request
removed its signature from the day and made the run write to freed memory. A
path of quotes and accented letters stopped the mail of the day.

The yuno reads the time of an error line from the bytes ` HH:MM:SS` after
the date, when they are there. A request with a newline (`%0A`) in its path
splits its error line, and the visitor writes the second line, for example
`2026/09/01€:€€€" failed ...`. That line is an error with no time. Up to
7.32.13 the yuno took the time from byte 11, inside a character, did not
build the signature, and logged an ERROR for each such request. A line whose
signature the yuno cannot keep is counted in `unparsed`, with one warning for
the run (*"Error lines left out of every signature"*).

**Who the top clients are.** The first rows of *Top clients* and *Top
offenders* carry the country, the organization that holds the network, and
the network name, looked up in the registries over RDAP (the JSON successor of
whois). See [below](#webstats-whois).

A probe is matched on the **percent-decoded** path, so the scanner that asks
for `/%2eenv` is counted with the ones that ask for `/.env`.

**Every IPv4 address in the mail is written `[a.b.c.d]`**: OVH's relay read a
bare `34.140.132.132` as a phone number and delivered the mail to nobody. What
only separates stays outside (`[34.1.2.3].`, `[34.1.2.3]:443`,
`client:[34.1.2.3]`, `[10.0.0.1]-[10.0.0.9]`, and an IPv6 address that ends
in one is bracketed whole: `[::ffff:34.1.2.3]`, `[64:ff9b::34.1.2.3]`). An address
glued to a word, a slash or a dot is a version and stays as it is
(`Chrome/142.0.0.0`, `nginx-1.25.3.1`). The stored record keeps the plain
address.

## Configuration

| Attribute | Default | Purpose |
|-----------|---------|---------|
| `access_log_paths` | the nginx tree | Access logs. The yuno also reads each `<path>.1` |
| `error_log_paths` | the nginx tree | Error logs, same rule |
| `report_hour` / `report_minute` | 6 / 0 | Local time of the daily run. The stat `next_run` (epoch seconds) says when it is armed for. A run never arms its own slot again |
| `send_email` | `true` | `false` keeps the record and skips the mail |
| `email_to` | — | Destination |
| `email_from` | — | Sender. `"(^^__hostname__^^)@domain"` names the node. Empty: the sender is left to the email service |
| `email_service` | `emailsender` | Service that sends |
| `top_n` | 20 | Rows per top table, and the vhosts the record keeps |
| `max_distinct_keys` | 50000 | Keys of each counter map (paths, 404s, referrers, agents, clients, error signatures). A node that sets it keeps its value |
| `max_vhosts` | 10000 | Vhost names a run keeps. A request for a new name past it adds to `other_vhosts` |
| `max_visitors` | 5000 | Visitors a run keeps, and pairs of a vhost and a visitor. A fetch of a visitor past it adds to `visitors.past_cap` |
| `internal_networks` | — | Address prefixes of our own that the yuno cannot know, for example an office: not counted as clients, nor as visitors. A prefix is text, so end it with a dot: `["198.51.100."]` |
| `private_is_internal` | `true` | A private address is ours. Set it to `false` where the people that use the site are on a private network, or nginx is behind a proxy with a private address |
| `asset_extensions` | `.js`, `.css` | What a browser fetches to draw a page |
| `bot_agents` | the usual marks | A user agent that says it is a crawler, a headless browser, or a browser that a test drives (`Playwright`) |
| `new_visitor_days` | 30 | History that decides whether a visitor is new |
| `visitor_salt` | — | Salt of the visitor fingerprint |
| `keep_days` | 400 | Days of aggregates kept |
| `keys_file` | — | [Encryption at rest](#webstats-keys-file) of the daily records (7.46.0+). Empty: a plain store |
| `fail2ban_log_path` | `/var/log/fail2ban.log` | fail2ban's log, to say who was banned. Empty: not read |
| `whois_enabled` | `true` | Look up who the top clients are |
| `rdap_url` | `https://rdap.db.ripe.net/ip/` | RDAP service, the address is appended. Only `https` |
| `whois_rows` | 10 | Rows of each table of clients that are looked up |
| `whois_cache_days` | 30 | An answer younger than this is taken from the stored days |
| `whois_timeout` | 15000 | Milliseconds one lookup can take |

**What a visitor writes is capped.** A visitor chooses the path, the referer,
the user agent and the Host header, so each one is bounded before it is
counted:

- A key keeps 512 bytes at most (a vhost name or a client 254). A longer value
  is cut between two characters and ends with `…`, and `cut_keys` in the
  record counts the cut values of each counter:
  `"cut_keys": [{"counter": "not_found", "cut": 2}]`.
- A counter map keeps `max_distinct_keys` keys (50000). One address can fill
  every map with keys of 512 bytes: on a test day of 210000 such lines, the
  peak memory of the run was 322 MB, and 1134 MB with 200000, the default up
  to 7.32.13. A node that sets the attribute keeps its value, for example the
  cap of 7.32.13:

  ```json
  "global": {
      "C_WEBSTATS.max_distinct_keys": 200000
  }
  ```
- The record keeps the busiest `top_n` vhosts. `other_vhosts` adds up the rest,
  so the figures of the day still add up:
  `"other_vhosts": {"names": 2, "requests": 2, "bytes": 20, "status": {"2xx": 2}, "past_cap": 0}`.
- A run keeps `max_vhosts` names (10000), since each name holds a latency
  histogram. A request for a new name past the cap adds to `other_vhosts`, and
  `past_cap` counts it. `truncated` says the cut:
  `"truncated": [{"counter": "by_vhost", "dropped": 2}]`. To lower it in the
  batch config of a node:

  ```json
  "global": {
      "C_WEBSTATS.max_vhosts": 2000
  }
  ```

- A run keeps `max_visitors` visitors (5000), and as many pairs of a vhost
  and a visitor. A visitor is a person, and the busiest day of a node has
  some hundreds. But the visitor chooses the address (an IPv6 prefix, a
  botnet) and the Host header, and each visitor is a fingerprint in the
  record of the day. A fetch past the cap is not kept: it adds to
  `visitors.past_cap`, `truncated` says the cut, and the mail says
  *"at least 2 visitors"*:
  `"visitors": {"count": 2, "past_cap": 1, ...}`,
  `"truncated": [{"counter": "visitors", "dropped": 1}, {"counter": "visitors_by_vhost", "dropped": 1}]`.
  To raise it for a busy site:

  ```json
  "global": {
      "C_WEBSTATS.max_visitors": 20000
  }
  ```

Up to 7.32.13 a key kept 4095 bytes, a run kept up to 200000 vhost names
(about 300 MB) and 200000 visitors (a day of 2 M addresses grew the run to
701 MB, and its record to 3 MB), and the record kept every name for 400
days.

The maps and the record of a run are freed when the run ends: the record is
in the store, and `get-report` and `preview-report` read it there. Then the
yuno gives the free memory back to the system (`malloc_trim()` of glibc), so
its resident memory (RSS) goes back to about its size before the run. For
example, on a synthetic day where one address fills every map with keys of
512 bytes, the RSS is 6 MB before the run, 248 MB at the peak and 6 MB after
the run. Without the trim it stays at 243 MB, because a free gives the memory
back to malloc only. Up to 7.32.13 the maps stayed until the next run, so the
peak of a day under attack stayed reserved for a day.

A batch config that turns the lookups off, for a node that cannot reach the
registries:

```json
"global": {
    "C_WEBSTATS.whois_enabled": false
}
```

(webstats-whois)=
## Who the top clients are

One RDAP service answers for every address: RIPE redirects an address it does
not hold to the registry that does (`8.8.8.8` → ARIN, `1.1.1.1` → APNIC), and
the lookup follows the redirect. The row of the record gets:

```json
{"key": "198.51.100.23", "count": 9,
 "whois": {"country": "FR", "org": "Example Hosting", "net": "EXAMPLE-NET-1",
           "range": "198.51.100.0 - 198.51.100.255", "source": "rdap.db.ripe.net",
           "looked_up_at": 1790072400}}
```

and the mail prints `198.51.100.23  FR  Example Hosting EXAMPLE-NET-1  9`.

- **The stored days are the cache.** An address answered in the last
  `whois_cache_days` days is taken from those records and not asked again, so
  a normal run asks only for the addresses it has not seen this month.
- **A lookup never stops the mail.** A registry that does not answer within
  `whois_timeout`, or refuses, leaves `{"error": "timeout"}` on the row, a
  warning in the log and `lookup failed: timeout` in the mail. A failure is
  not cached: the next run asks again.
- Private, loopback and link-local addresses are never asked.
- The record says how the names were obtained, and the mail prints it under
  *Sources*: `"whois": {"enabled": true, "cached": 7, "looked_up": 3, "failed": 0}`.
- The node must reach the registries on port 443.

(webstats-fail2ban)=
## Who fail2ban banned

Each row of *Top clients* and *Top offenders* also says whether fail2ban banned
the address that day, read from `/var/log/fail2ban.log` and its last rotation:

```json
{"key": "45.148.10.1", "count": 6,
 "banned": {"bans": 1, "at": "10:08", "jails": ["yuneta-nginx-probe"],
            "ban_number": 3, "ban_time": "4d 00:00:00"}}
```

The mail prints `banned 10:08 #3 (4d 00:00:00)` or `not banned`. `ban_number`
and `ban_time` appear when the escalating bans of
`tools/fail2ban/install-probe-ban-escalation.sh` are installed.

- `"banned": false` is written only when the log was read. When the log is not
  readable (RHEL ships it `root:root 0600`), the rows say nothing and **Needs
  attention** says why. `tools/fail2ban/make-fail2ban-log-readable.sh` fixes
  the permissions.
- **Needs attention** warns when fail2ban counted bans that it did not apply,
  with the jail and the action: *"fail2ban counted bans that it did not apply: an action
  failed 77 times (jail sshd, action nftables: 77)"*. The usual cause is a
  command that is not installed (`nft`). The row of the client says
  `banned 03:51, not applied`. In the record they are
  `"fail2ban": {"failed": 77, "failed_by_jail": {"sshd": {"nftables": 77}}}`
  (7.43.0+).
- **Needs attention** also warns when none of the top offenders that probed 3
  times or more was banned: the jail is probably watching nothing.
- A ban lands at the end of a scan (a scan is a few hundred requests in a few
  seconds), so a scanner appears in *Top offenders* with its whole count and
  banned at the same time.

(webstats-attention)=
## What needs attention

The report starts with **Needs attention**: what somebody must look at. The run of each day also writes each of those lines in
the log, as an ERROR (after 7.48.0). So [`logcenter`](#yuno-logcenter) has them with the other errors of the node, also when the
node sends no mail:

```json
{
    "gclass": "C_WEBSTATS",
    "msgset": "Operational",
    "msg": "Web report needs attention",
    "reason": "server errors (5xx)",
    "text": "25 server errors (5xx), listed in the report.",
    "date": "2026-12-30"
}
```

`text` is the line of the mail, and `date` is the day of the report. `reason` has no figure, so the same fault has the same name
each day. The summary of `logcenter` has one entry for each `reason`
([`summary_details`](#logcenter-summary-details)):

| `reason` | When |
|----------|------|
| `nothing was read for the day` | The logs have no request and no error of that day |
| `server errors (5xx)` | A request got a status 5xx |
| `lines not read by the parser: <file>` | The file has lines with another format |
| `log rotation stalled: <file>` | The web server still writes in the rotated file |
| `the log of fail2ban could not be read` | See [Who fail2ban banned](#webstats-fail2ban) |
| `fail2ban counted bans that it did not apply` | The same |
| `fail2ban banned none of the top offenders` | The same |
| `a counter hit its cap: <counter>` | The day has more names than the counter keeps |
| `new error: <signature>` | The error log has an error that the day before did not have |

- The run of the schedule writes them, and so do `analyze-now` and `send-yesterday`. `report-day` and `send-today` do not.
- One run writes 20 records at most. The last one has the `reason` `(others)`, and its field `others` says how many there are.
- To read the whole report, use `preview-report report_date=2026-12-30`.

If robots fill the list with files that do not exist (`new error: [error] open() "/srv/www/aaa.php" failed`), nginx writes an
error for each of them. They are in the access log too, with the status 404, and the report counts them from there. Put this line in
the `http` block of `nginx.conf`, and run `sudo systemctl reload yuneta-webserver`:

```nginx
http {
    log_not_found  off;
```

The packages write that line in the `nginx.conf` that they make on a first install (after 7.48.0). They never change the file of a
node that has one.

## Installing it on a node

`webstats` goes in the **utilities batch of the node's operations repo**, next
to [`emailsender`](#yuno-emailsender) and [`logcenter`](#yuno-logcenter) — the
same realm the node's `create-*.sh` script builds. That is what makes a node
rebuilt from zero come up reporting instead of waiting for somebody to remember
it:

```
{"command": "-install-binary id=webstats content64=$$(webstats)"}
{"command": "-create-config id=webstats.<node> content64=$$(./webstats.<node>.json)"}
{"command": "-create-yuno id=3 realm_id=<utilities realm> yuno_role=webstats yuno_name=<node> must_play=1 yuno_tag=util"}
```

The package delivers the binary: the `.deb` and the `.rpm` ship
`outputs/yunos/` whole, so `install-binary` finds it even on a node that
carries no SDK sources.

**The default is the nginx tree**, `/yuneta/bin/nginx/logs/access.log` and
`error.log`, and the `.1` of each. Set `access_log_paths` and
`error_log_paths` only when the logs of the node are somewhere else. A file
of the list that is missing is logged as the warning *"Cannot open log
file"*, and the report lists it under Sources. So is a symbolic link, a fifo
or a directory: the yuno reads only plain files (7.47.0+). If a log of the
node is a link, put in the list the path of the file that it names:

```json
{"access_log_paths": ["/var/log/nginx/access.log"]}
```

Up to 7.34.0 the default read the openresty tree too, and
`/etc/yuneta/webserver` named the tree that must be there. nginx is now the
only web server, and the yuno does not read that file any more.

## Commands

| Command | Description |
|---------|-------------|
| `help` | Command help |
| `analyze-now` | Build the report of yesterday, now. It also writes in the log [what needs attention](#webstats-attention) |
| `send-yesterday` | Build the report of yesterday and mail it, whatever `send_email` says |
| `send-today` | Build the report of today, from midnight until now, and mail it, whatever `send_email` says. The report is not stored |
| `report-day report_date=YYYY-MM-DD [send=1]` | Rebuild any day still on disk |
| `get-report report_date=YYYY-MM-DD` | The stored record of a day |
| `list-reports` | The days held in the store |
| `list-sources` | The files it will read, whether each is readable now, and whether a missing one is expected (`missing_ok`) |
| `preview-report report_date=YYYY-MM-DD` | The mail body of a stored day, without sending it |

The day parameter is `report_date` and not `date`: `command-yuno` uses its whole
kw to select the yuno, so a parameter named like a field of the yuno record
matches no yuno and answers *"Yuno not found"*.

(webstats-report-email)=
## The mail of the report

`webstats` gives each report to its `email_service`. If the link to
`emailsender` is down, the report waits in memory and goes when the link opens.
The log says the two moments:

| Level | Message |
|---|---|
| WARNING | *"The email service does not take the report: it waits for its link"*, with the `date` of the report and how many wait (`waiting`) |
| INFO | *"Reports that waited for the email service, sent"* |

Up to 10 reports wait, and they go in order. If there are more, `webstats` drops
the oldest and logs the WARNING *"Too many reports wait for the email service: the
oldest is lost"*, with its `date`. If `webstats` pauses or stops with reports
waiting, their mails are lost, and the WARNING *"Pausing with reports not sent:
they are lost"* says how many and the oldest `date`.

A lost mail is not a lost report. The report of each finished day is in the store.
To send it again, use its date:

```
$ ycommand -c 'command-yuno yuno_role=webstats service=webstats command=report-day report_date=2026-12-26 send=1'
webstats^mynode: reading the logs of 2026-12-26
```

Up to 7.42.4 `webstats` did not look at the answer of `emailsender`. The mail of a
report built with the link down was lost. The log had only the WARNING *"Not in
session"* of the link.

## Persistence

One TimeRanger2 topic, `daily_stats`, keyed by the date. Only the aggregates —
the rotated `.gz` files are the archive. A day reported twice keeps both
records and the newest answers, which is what makes `report-day` repeatable.

A run that reads nothing does **not** replace a run that read something: it is
abandoned with a warning. Without that, rebuilding a day whose log already
rotated away overwrites a good record with an empty one.

(webstats-keys-file)=
### Encrypted reports

With `keys_file` the daily records are encrypted in the disk (7.46.0+). Make the keys with the agent
(`create-store-key name=webstats`), and put their path in the configuration of the yuno:

```json
"global": {
    "webstats.keys_file": "/yuneta/agent/keys/webstats.keys"
}
```

When the store is encrypted and the file is not there, the yuno exits with code 0 at its start. After a rotation, send `reload-keys` to the service
`tranger_webstats`. The date of each record stays in clear, and so do the logs of nginx.

## Debugging

| GClass | Level | Shows |
|--------|-------|-------|
| `C_WEBSTATS` | `parse` | The lines the parser rejected, with the line |
| `C_WEBSTATS` | `report` | The built record before it is sent |
| `C_WEBSTATS` | `whois` | Each RDAP request and the status of each answer |
| `C_LOG_READER` | `read` | File opened, chunks, EOF |

Enable with
`ycommand command-yuno id=<id> service=__yuno__ command=set-gclass-trace gclass=C_WEBSTATS set=1 level=parse`.

`parse` is the one that matters: it is the only way to see a log format change
that the parser silently tolerates.
