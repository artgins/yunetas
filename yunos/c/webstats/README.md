# webstats: design

Status: working. `webstats` is a yuno that reads the logs of the web server of
its node (nginx). It makes a daily report of traffic, errors, and
probes, and sends the report by email through `emailsender`.

Run one yuno on each node. Each node reports on its own logs and sends its own
email. To use it:

1. Set `email_to` in the batch configuration of the yuno (§6).
2. After the install, run the command `list-sources`. Make sure that the yuno
   can read each log file whose `missing_ok` is `false`, and that no rotation
   is stalled (§3.2, §9.1, §11).
3. To get the report of yesterday now, run `analyze-now`. To get the report of
   today by mail, until now, run `send-today`. To build the report
   of another day again, run `report-day report_date=YYYY-MM-DD` (§11).

The rest of this document is the design. Each day, the yuno reads the logs of
that day and makes the full record of section 7. It keeps the record in
TimeRanger2, compares the day with its own history, and mails the result as
HTML.

## 1. Why a yuno and not goaccess

`goaccess` gives the traffic tables with one command. It does not give what
this yuno is for:

- A sealed node has no SSH. After `NODE_SEALING.md`, the only way to look at a
  node is from inside it, outward. A tool that you must log in to run is a task
  that stops on the day that the node is sealed.
- The daily numbers stay in TimeRanger2, so the report can tell what changed,
  not only what happened.
- The report leaves the node through `emailsender`, the mail path the suite
  already owns.
- The agent can ask the yuno for any past day with a command.

The suite already ships every binary in `outputs/yunos/` in the `.deb` and the
`.rpm`, so a new yuno here reaches the five nodes with no change to packaging.

## 2. What it does not do

- It does not ban. `fail2ban` bans, with the `yuneta-nginx-probe` filter that
  the packages install. This yuno counts probes, names the top clients, and
  tells which of them fail2ban banned (§7.4).
- It does not keep the raw log lines. The rotated `.gz` files are the archive
  for 30 days. Only the daily aggregates go to TimeRanger2.
- It does not speak SMTP. `emailsender` does.
- It does not follow the log in real time. See §4.
- It does not geolocate. The country and the organization of a client are
  taken from the network registries (§7.3), not from a GeoIP database.

## 3. Where the logs are

The web server, nginx, writes to this tree:

```
/yuneta/bin/nginx/logs/access.log            /yuneta/bin/nginx/logs/error.log
```

Up to 7.34.0 the packages also carried openresty, which wrote to
`/yuneta/bin/openresty/nginx/logs/`.

`logrotate` rotates them each day, keeps 30, and compresses with
`delaycompress`. Thus the file of the previous day is `access.log.1`, and it is
not compressed. The normal daily path never needs gzip. There is no zlib in
`outputs_ext`, so a backfill older than two days is out of scope for phase 1
(§13).

### 3.1 Three generations of line format

The log format was extended twice. All three generations are in the 30 days of
rotated files, and two of them are in the same file until the next rotation.

| Generation | Fields | Quotes |
|---|---|---|
| combined | the stock nginx format | 6 |
| `+ $host` (2026-08-05) | `$host` at the end | 8 |
| `+ times` (this change) | `$request_time`, `$upstream_response_time` | 10 |

Each generation only appends. Everything before it stays the same, byte for
byte. Thus the field positions that `awk`, goaccess, and the factory fail2ban
filters use continue to work.

⚠️ **The parser must be tolerant, not strict.** A parser that demands 10 quotes
drops every line written before the change, and every line of a node whose
configuration is not updated yet. It must read what is there and leave the
rest unset.

⚠️ **Count the quotes on a copy.** In awk, `n=gsub(/"/,"x")` changes `$0`, and
the later `match` finds nothing. The same trap applies to any in-place scan.

### 3.2 The tree that must be there

If `access_log_paths` and `error_log_paths` are empty, the yuno reads the
nginx tree: `access.log`, `error.log`, and the `.1` of each. Every file of
the list must be there, the default ones and the ones that you configure.
When one is missing, the yuno logs the warning *"Cannot open log file"*, and
the report lists the file under Sources. A symbolic link, a fifo or a directory
in place of a log is not read either (7.47.0+), because the user of the web
server owns the directory of the logs. `list-sources` (§11) shows each file
with `missing_ok` false:

```json
{"path": "/yuneta/bin/nginx/logs/access.log.1", "kind": "access", "readable": true, "missing_ok": false}
```

Up to 7.34.0 the default was two trees, nginx and openresty.
`/etc/yuneta/webserver` (attribute `webserver_choice_path`) named the tree
that must be there, and a missing file of the other tree was not logged.
nginx is now the only web server, and the attribute is removed.

## 4. The line sets the day window, not the file

This is the decision that keeps the yuno small.

The yuno does not keep a read offset, and it does not hook into `postrotate`.
To make the report of day D, it opens `access.log` and `access.log.1`. It reads
the `[$time_local]` of every line. It keeps the lines whose time is inside
`[D 00:00, D+1 00:00)`, in the time zone offset that the line itself carries.

⚠️ **The stamp is the field just before the request, not the first `[` of the
line.** `$remote_user` comes before the stamp, and it is the user of a Basic
authorization: the visitor writes it. A scanner that sends the user `[` (base64
`Wzp4`, for `[:x`) makes nginx write this line:

```
198.51.100.7 - [ [05/Aug/2026:10:00:08 +0200] "GET /.env HTTP/1.1" 404 154 "-" "-"
```

The yuno takes the last `[` before the first `"`. The access log escapes a `"`
in a field, so the first `"` opens the request. Up to 7.32.13, the yuno took the
first `[`. Then such a line was of no day, and a scanner hid its probes from
the report with one header.

What this gives:

- No state. No offset file, no inode tracking, nothing to repair.
- No coupling to logrotate. `logrotate.timer` fires when systemd wants.
  `delaycompress` moves the compression by one day. `sharedscripts` makes
  "which file is yesterday" ambiguous. None of it matters.
- Idempotent (safe to run again). You can run `report-day date=2026-08-05`
  again, and it gives the same record.
- Repairable. A yuno that was down does not lose the day, if the file is still
  there.

The cost is to read two files and not one. Measured on the five nodes, a day
is 1.5 MB to 3.5 MB. It is not a cost.

## 5. Architecture

```
webstats (yuno)
└── webstats  C_WEBSTATS       service, default_service
    ├── timer     C_TIMER      the daily schedule
    ├── whois     C_TIMER      the time of one lookup, and of its client's stop
    ├── reader    C_LOG_READER one per file being read (created, used, destroyed)
    └── whois     C_PROT_HTTP_CL one per lookup (created, used, destroyed)
        └── whois C_TCP        built by C_WEBSTATS, which listens to its EV_STOPPED

The two continuations of a run -- take the next file, read the next chunk --
are not timers. They are events the gobj posts to itself with
`gobj_post_event()`, delivered on the next cycle of the event loop.
```

### 5.1 C_WEBSTATS (service)

Owns the schedule, the accumulators, the report, and the commands.

States. The lifecycle is states, not flags. Thus a command that arrives at the
wrong moment fails loudly and names its sender.

| State | Meaning |
|---|---|
| `ST_IDLE` | waiting for the next scheduled run |
| `ST_READING` | one or more readers are feeding lines |
| `ST_LOOKING_UP` | asking the registries about the top clients (§7.3) |
| `ST_REPORTING` | building the report and handing it to `emailsender` |

Events in:

- `EV_TIMEOUT`: the schedule. In `ST_LOOKING_UP`, the lookup timer.
- `EV_LOG_LINES`, `EV_LOG_EOF`, `EV_LOG_ERROR`: from the readers.
- `EV_NEXT_FILE`: posted to itself.
- In every state, while mails wait (§9.2): `EV_ON_OPEN`, `EV_ON_CLOSE`,
  `EV_ON_OPEN_ERROR`, `EV_ON_ID_NAK`, from the link of the email service.
- In `ST_LOOKING_UP`: `EV_ON_OPEN`, `EV_ON_MESSAGE`, `EV_ON_CLOSE` (from the
  lookup client), `EV_STOPPED` (from its C_TCP), and `EV_NEXT_LOOKUP` /
  `EV_LOOKUP_DONE` (posted to itself).

Events out: `EV_REPORT_READY` (`EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS`). With it, a
future consumer (controlcenter, a SPA view) can take the report and not touch
this yuno. It carries the report of the day, the one that is mailed. When a
run reads nothing for a day already stored with data, that is the stored
report, not the empty one that the run read.

Work starts in `mt_play`, not in `mt_create`. `mt_create` creates the timer.

Why `EV_NEXT_FILE` and not a deferred `EV_TIMEOUT`: a file ends inside the
publish stack of the reader, so the reader cannot be destroyed there. The
continuation must cross a cycle of the loop, and it carries its own name. The
`machine` trace says `EV_NEXT_FILE` and not `EV_TIMEOUT`. The FSM does not have
to use the state to tell the schedule and the continuation apart. The schedule
is still disarmed while a run goes, because `EV_TIMEOUT` means "it is the
hour", and only `ST_IDLE` knows what to do with it.

### 5.2 C_LOG_READER (child)

Turns one file into events. It knows nothing about nginx.

- Opens the file and reads it in bounded chunks, one chunk in each action, so
  the loop continues to run other work. A single read of a multi-megabyte file
  inside one action blocks the loop and hides the work from the `machine` trace.
- ⚠️ **io_uring is not used for this, and cannot be used yet.**
  `yev_create_read_event()` submits its reads with offset 0. That is correct
  for a socket and wrong for a regular file: every chunk reads the head of the
  file again. No gclass in the tree reads a regular file this way, so nothing
  showed it before. The reader uses `read(2)` and continues when it posts
  `EV_READ_CHUNK` to itself. The correct fix is to give yev a read offset. That
  is a kernel change, and it needs its own decision. The events that this
  gclass publishes do not depend on which of the two it uses.
- Splits chunks into lines and publishes `EV_LOG_LINES` with an array of
  complete lines.
- ⚠️ **A line crosses the chunk boundary.** The reader keeps the tail of a
  chunk that has no newline, and puts it before the next chunk. This is the
  classic bug of every chunked reader: it loses one line for each chunk. That
  is a small and stable percentage, so the numbers look plausible and are
  wrong.
- Ends with `EV_LOG_EOF` (with the line count) or `EV_LOG_ERROR`.
- Two kinds of line do not go out as they are. A line longer than
  `max_line_size` is skipped. A line that is not UTF-8 is repaired:
  each byte that is not part of a character becomes U+FFFD (`�`), and the
  line goes out. A json string must be UTF-8, and nginx does not escape the
  error log. For example, a probe for `/%C0%AE%C0%AE/etc/passwd` (an overlong
  `.`) writes the bytes `C0 AE` into the error line. The reader logs neither
  kind. `EV_LOG_EOF` counts them (`too_long`, `not_utf8`), and `C_WEBSTATS`
  logs one warning for its whole run:

  ```
  "msg": "Log lines skipped as too long, or repaired as not UTF-8", "too_long": 2, "not_utf8": 1
  ```

  A visitor makes each kind with one request. One request with long headers
  gives an access line of 100 KB to 120 KB, because nginx escapes each byte
  above 126 as 4 bytes (tested with nginx 1.31 and its default buffers). Thus
  `C_WEBSTATS` sets `max_line_size` of its readers to 256 KB, the same as
  their `chunk_size`. The default of the gclass is 64 KB. A probe whose line
  is 120 KB is in the probes, the clients and the 404 of the report. A line
  longer than 256 KB is skipped and counted. Up to 7.32.13, the reader of the
  yuno skipped a line longer than 64 KB. Then one request with padded headers
  took its scanner out of the report, and only `too_long` counted it.

  The reader never gives the istream more than it can hold, and it skips a
  long line up to its newline, in this chunk or in the next ones. The lines
  after it are read. Up to 7.32.13, a long line filled the buffer of the
  istream: the buffer logged three errors, and the reader lost the rest of
  its chunk (256 KB of lines) and the first line of the next chunk. The yuno
  also dropped a line that is not UTF-8, with no word.
- If it cannot open the file, it logs the warning *"Cannot open log file"*
  and publishes `EV_LOG_ERROR`. It does the same for a file that is not a plain
  file (a symbolic link, a fifo, a directory), also with `missing_ok`. The attribute `missing_ok` (default `false`)
  removes the warning for a file that does not exist, and only for that
  cause. `C_WEBSTATS` sets it on the files of the tree that the node does not
  name (§3.2).
- CHILD subscription model: it publishes to its parent, which declares both
  events in its FSM.

### 5.3 Why the one timer left here is not polling

The framework forbids a timer that sends the same query again to see if
something changed. The daily timer in this yuno is a schedule. It fires one
time each day because the report is defined for each day, and no producer can
publish the event in its place. The continuations that looked like timers are
now posted messages, which is what they always were. The code carries this
comment, so that nobody removes the timer later as a discarded pattern.

The `whois` timer is not polling either. It is a limit: the maximum time of
one lookup. C_TCP tries a failed connection again and tells nobody while it
does it. Without this limit, a registry that is down holds the daily run in
`ST_LOOKING_UP` for ever.

## 6. Configuration

Attributes of `C_WEBSTATS`. You can set all of them from the batch configuration.

| Attribute | Type | Default | Meaning |
|---|---|---|---|
| `access_log_paths` | list | the nginx tree | files to read for the access log |
| `error_log_paths` | list | the nginx tree | files to read for the error log |
| `report_hour` | int | 6 | local hour of the daily run |
| `report_minute` | int | 0 | minute of the daily run |
| `send_email` | bool | true | false leaves the record and skips the mail |
| `email_to` | str | — | destination |
| `email_from` | str | — | sender. `"(^^__hostname__^^)@domain"` names the node. Empty leaves it to the email service |
| `email_service` | str | `emailsender` | service that sends |
| `top_n` | int | 20 | rows in each top table, and the vhosts that the record keeps (§7.1) |
| `max_distinct_keys` | int | 50000 | cap for each counter map (§8.3). A key keeps 512 bytes at most. A node that sets it keeps its value |
| `max_vhosts` | int | 10000 | cap of the vhost names of a run. The requests of a new name past it add to `other_vhosts` (§8.3) |
| `max_visitors` | int | 5000 | cap of the visitors of a run, and of the pairs of a vhost and a visitor. A fetch of a visitor past it adds to `visitors.past_cap` (§8.3) |
| `rotation_stall_minutes` | int | 120 | a `<path>.1` newer than its `<path>` by more than this says the server never reopened (§9.1.1). `0` disables the check |
| `probe_patterns` | list | mirrors the fail2ban filter | what counts as a probe |
| `internal_networks` | list | — | prefixes of our own addresses that the yuno cannot know, for example an office: not counted as clients, nor as visitors |
| `private_is_internal` | bool | true | a private address is ours. Set it to `false` where the people that use the site are on a private network |
| `keep_days` | int | 400 | days of aggregates kept |
| `asset_extensions` | list | `.js`, `.css` | what a browser fetches to draw a page |
| `bot_agents` | list | the usual marks | a user agent that says it is a crawler, a headless browser, or a browser that a test drives (`Playwright`) |
| `new_visitor_days` | int | 30 | days of history that decide whether a visitor is new |
| `visitor_salt` | str | — | salt of the visitor fingerprint (§8.5) |
| `fail2ban_log_path` | str | `/var/log/fail2ban.log` | the log of fail2ban (§7.4). The yuno also reads its last rotation. Empty: not read |
| `whois_enabled` | bool | true | look up the country and organization of the top clients (§7.3) |
| `rdap_url` | str | `https://rdap.db.ripe.net/ip/` | RDAP service. The yuno appends the address. It must be `https` |
| `whois_rows` | int | 10 | rows of each table of clients that are looked up |
| `whois_cache_days` | int | 30 | an answer younger than this is taken from the stored days |
| `whois_timeout` | int | 15000 | maximum milliseconds of one lookup (each redirect hop has its own) |

`report_hour` defaults to 06:00 and not to 00:05 on purpose. The window is
taken from the timestamps, so there is no reason to race `logrotate`. Also, a
report that is built at six is in the mailbox when somebody opens it.

Every count of days uses the calendar (`local_day.c`): the oldest day that
`keep_days` keeps, the `new_visitor_days` of history, the days back of the
comparison, and the age of a `whois_cache_days` answer (the same time of day,
N days before). Up to 7.25.20 they were `now - N*86400`, one hour off across
each change of hour. Near midnight, the oldest day kept, or the window of new
visitors, moved by one day two times each year.

The stat `next_run` tells the time of the armed schedule (epoch seconds). A run
reports the day before its slot (the scheduled time of a run). When the run
ends, the next armed slot is always one whose DAY has not run
(`next_slot_after()` in `local_day.c`). Two cases needed this:

- A timer that fires a little before its slot, with a run that also ends
  before the slot, found that same slot still ahead.
- On the day of the autumn change, a `report_hour` of 2 resolves to the SECOND
  02:00, which reports the same day as the first.

Up to 7.25.20, both cases armed the slot again: the day ran, and was mailed,
two times. Each slot is built from its date and `report_hour:report_minute`.
On the day after the spring change, a 02:30 that fell in the gap is 02:30
again, not the 03:30 that it was normalized to.

A request of ours is not a client and not a visitor. On the company server,
the clients that hammered Keycloak were our own nodes, and the "top clients"
table showed the suite talking to itself. The yuno knows these as ours, with
no configuration:

- A yuno, by its user agent: `yuneta-<version>`, for example
  `yuneta-7.34.53`. The HTTP client and the websocket of the SDK send it. Thus
  a fleet of 300 nodes needs no list of addresses. The download of
  `install-package` sends it too (7.34.55+). Before, it was a `curl`, and a
  node that serves packages counted the other nodes as clients.
- The addresses of the interfaces of the node. The yuno reads them at each
  run.
- A loopback or link-local address (`127.0.0.1`, `::1`, `169.254.x.x`,
  `fe80::`).
- A private address (`10.x`, `172.16.x` to `172.31.x`, `192.168.x`, `100.64.x`
  to `100.127.x`, `fc00::/7`).

Where the people that use the site are on a private network, or nginx is
behind a proxy with a private address, the last rule hides them all. There,
turn it off:

```json
"C_WEBSTATS.private_is_internal": false
```

Anybody can write the user agent of a yuno. Thus the record counts those
requests in `own_yunos`, with the addresses that sent the most, and the mail
shows one line below the top clients: *"Not in the table: 120 requests of our
yunos, from 6 addresses"*. A number that is too high is worth a look.

A probe of ours still counts as a probe, because a probe from inside is worth
a look.

`internal_networks` is for the rest: an address that the yuno cannot know. For
example, the public address of an office, or a node that calls with `curl`:

```json
"internal_networks": ["198.51.100."]
```

Up to 7.34.53, this list was the only rule. Each node had to list the
addresses of all the others.

A prefix is compared with the start of the address as text. Thus `"10."`
covers `10.0.0.0/8`, and `"198.51.100.7"` also covers `198.51.100.70` to
`198.51.100.79`: end a prefix with a dot. Up to 7.32.13, an address of the
list was still a visitor when it fetched a piece of the page.

## 7. What it computes

### 7.1 Access log

- Visitors, and how many are new. This is the number that the report exists
  to give: how many people used the site, not how much traffic arrived.
  A visitor is an address that asked for a piece of the page and got it (2xx).
  A piece of the page has an extension of `asset_extensions`, `.js` or `.css`
  by default. Also, the user agent of a visitor carries no mark of `bot_agents`. That is the honest signal. A
  browser fetches the page and its sub-resources. A scanner with a browser
  user agent asks for one URL and leaves. Measured on 2026-08-06 on a staging
  node: 1346 addresses claimed to be a browser, and 71 ever fetched a script.
  The yuno excludes a declared crawler, although Googlebot does run JavaScript.
  It also excludes a headless browser (`HeadlessChrome`): a program drives it,
  for example a test run or a scraper, and never a person. Only Chromium says
  so in its user agent. A headless Firefox sends the user agent of a Firefox.
  Thus the QA drivers of the SDK and of its applications add the mark
  `Playwright` at the end of the user agent of the browser that they drive,
  and `bot_agents` holds that mark. For example, a QA run with Firefox
  fetches the page as
  `Mozilla/5.0 (X11; Linux x86_64; rv:142.0) Gecko/20100101 Firefox/142.0 Playwright`.
  Up to 7.32.13, every QA run was a visitor. An address of `internal_networks`
  is not a visitor either (§6).
  `full_page` counts the visitors that fetched five pieces or more, which is
  what it costs to draw a whole page.
  A run keeps `max_visitors` visitors at most (§8.3). Past the cap, the
  record and the mail say *at least*.
  A new visitor is a visitor whose fingerprint is in none of the last
  `new_visitor_days` (30) days that are stored. The record tells over how many
  days the yuno compared it. A day that is not in the store cannot tell that
  somebody was there, so on a fresh install everybody is new.
  ⚠️ **It is a floor, not a census.** Several people behind one NAT count as
  one. A returning reader with a warm cache fetches no asset at all. A site
  with no JavaScript or CSS has no visitors by this measure. A vhost that
  turns its log off for `/assets/` hides the bundle from this measure too: a
  page load then leaves only the small scripts of the root in the log, and no
  single load reaches `full_page`. It answers "did anybody use this today",
  and it does not answer "how many people".
- Totals: requests, bytes, distinct clients, status classes 2xx/3xx/4xx/5xx.
- For each hour: 24 counters.
- For each vhost (`$host`): requests, the 2xx / 4xx / 5xx split, bytes, and its
  own latency histogram. `$host` was added for this.
  The 2xx column answers the question that the other two cannot: how much of
  the traffic served somebody. A vhost with 205 requests, all 205 of them 4xx,
  is not a site with visitors. It is a name that somebody scans.
  Byte counts print in KB/MB/GB. On `145695002`, the reader has to count the
  digits.
  The record keeps the busiest `top_n` vhosts. `other_vhosts` adds up the
  rest: how many names, their requests, bytes, and status classes. Thus the
  figures of the day still add up. A run keeps `max_vhosts` names at most
  (§8.3). The mail shows the same rows, and tells how
  many more names answered. The name is the Host header, so anybody can invent
  one. The first mail from a staging node listed 52 rows, and half of them
  were forged names with one request each. Up to 7.32.13, the record kept
  every name for 400 days, and every run read it again.
  The yuno counts distinct clients one time, globally, and not for each vhost.
  A set of addresses for each name multiplies the worst case by the number of
  vhosts, and the number that people read is the total.
  A line of the first generation has no `$host`, so it goes under `-`. That
  name is the mark of a node whose configuration is not updated yet.
- Every 5xx in full, with time, vhost, request, status, and client. Not a
  counter, but the lines. Capped, and the record reports the cap (§8.3).
- Top paths, top 404 paths, top referrers, top user agents, top clients.
  The 404 table separates real broken links from probes, which the yuno counts
  separately.
- Probes: requests that match `probe_patterns` (any `.php`, `.env`, `.git`,
  `.aws`, `.ssh`, `.svn`, `.hg`, `/wp-*`, `/cgi-bin`), with the count, the
  distinct clients and the top offenders.
  ⚠️ **The filter must not key on the status code.** A SPA vhost
  (`try_files … /index.html`) answers 200 to any path. That is the bug that
  made the packaged fail2ban filter blind on both console vhosts.
  The yuno matches the patterns against the percent-decoded path. Thus a
  scanner that writes `/%2eenv` is counted with the scanners that write
  `/.env`. Write the patterns only in their plain form. To add the encodings to
  the list is a game with no last move (`%2E`, `%2f`, and the combinations of
  both).
- Latency, when the log format carries it (§10): count, sum, max, and a
  fixed histogram, for each vhost and in total.
  Buckets, in seconds:
  `0.005 0.01 0.025 0.05 0.1 0.25 0.5 1 2.5 5 10 +inf`.
  A histogram and not a list of samples: the memory is bounded for any
  traffic. The buckets of two days can be added, so the weekly view costs
  nothing.
  p50/p95/p99 are the upper edge of the bucket that the percentile falls in,
  not an interpolation. "p95 is at most 0.5 s" is true. A number invented
  between two edges is not true. A percentile above the last edge is `-1` in
  the record and prints as `>10s` in the mail. Printed as a number, it looks
  like a broken field, not like an answer.
  The mail also tells over how many requests the yuno measured the latency.
  Only the newest `log_format` carries a time. Thus on the day that the format
  changed, it covered 2034 of 8711 requests. A reader who does not know that
  reads the p95 as the whole day.
  ⚠️ **A percentile is not a diagnosis.** On 2026-08-06 `yuneta.io` showed a
  p95 of 10 s. All 18 slow requests were one client in a two-minute window.
  It fetched static `/build/*.js` over HTTP/2 with no upstream, and most of
  them delivered 0 bytes. Their times came in identical clusters
  (26.789 ×5, 28.312 ×9): one connection whose multiplexed streams all ended
  together. `$request_time` counts the read speed of the client, so a stalled
  browser looks exactly like a slow server. Read `ups=` and the client before
  you believe a tail.
  ⚠️ **The bucket index is a ceiling division.** A truncation puts the p95 of
  two measures on the first bucket. Then a day where one of two requests took
  half a second reports as a fast day.

### 7.2 Error log

The real findings were in this half. On 2026-08-05 the error logs held the
Keycloak connection refusals, the `client_max_body_size` hits of real users,
and 185 `bind() Address already in use` on `node-b`. These came from an
automation that believes that it starts nginx, and fails silently. None of it
was in the access log.

The yuno groups the lines by signature: the message without its variable parts
(`pid#tid`, `*connection`, `client:`, `server:`, `request:`, `upstream:`,
`host:`, and any number). For each signature, the record keeps the count, the
first and last time, and a sample: the first 512 bytes of one line. A
signature keeps at most 511 bytes.

⚠️ **A cut goes between two characters, never inside one.** nginx does not
escape the error log, so a path there can be text in any script. For example,
a request for `/x%E2%82%AC%E2%82%AC…` writes the path `/x€€…` into the line.
A signature or a sample cut inside a character is not UTF-8, and jansson
refuses it. Up to 7.32.13, such a request removed its signature from the
day, and the run then wrote to memory that it had freed.

⚠️ **The yuno reads the time from the bytes of a time, not from a position.** A
request with a newline (`%0A`) in its path splits its error line in two, and
the visitor writes the second line. For example, a request for
`/x%0A2026/09/01%E2%82%AC:…` gives this line:

```
2026/09/01€:€€€" failed (2: No such file or directory), client: 198.51.100.7, ...
```

The yuno takes the time only when the bytes after the date are ` HH:MM:SS`.
This line is an error of the day with no time, and its signature is
`N/N/N€:€€€" failed (N: No such file or directory)`. Up to 7.32.13, the yuno
took the time from byte 11, inside a character. Then it did not build the
signature, and it logged an ERROR with 512 bytes of the line for each such
request. When the yuno cannot keep the signature of a line, it counts the line
in `sources[].unparsed`, and it logs one warning for the run:

```
"msg": "Error lines left out of every signature", "not_grouped": 1
```

Only the lines at `[warn]` and above are errors. The yuno skips a line at
`[notice]`, `[info]` or `[debug]`. Every `nginx -s reload` writes a `[notice]`
(`signal process started`), whatever the level of the `error_log`, and a reload
is not a fault. Up to 7.32.13 each reload was an error of the report. On one
node, those notices were the only errors of a month. A line with no level after
its time stamp counts, so that the report shows it.

One `[warn]` is no error either: *the "user" directive makes sense only if the
master process runs with super-user privileges*. `yuneta-webserver` runs nginx
as a user that is not root (`yuneta-web`, or the user of the agents), and nginx says it at each start and
reload.

⚠️ **Count it as one event, not two.** An `error_page 404 /404.html` that points
at a file that does not exist writes one error line, the one for the failing
`404.html`. That line names the original request.

### 7.3 Who the top clients are

An address tells nothing to the reader of the mail. `45.148.10.1` with 600
probes is a number. `AD · TECHOFF SRV LIMITED (DMZHOST)` is somebody. Thus the
rows of Top clients and Top offenders carry the country, the organization that
holds the network, the network name, and its range.

The source is RDAP, the JSON successor of whois, over HTTPS:

```
GET https://rdap.db.ripe.net/ip/198.51.100.23
Accept: application/rdap+json

200  {"name": "EXAMPLE-NET-1", "country": "FR",
      "startAddress": "198.51.100.0", "endAddress": "198.51.100.255",
      "entities": [{"roles": ["registrant"], "handle": "ORG-EX1-RIPE",
                    "vcardArray": ["vcard", [["fn", {}, "text", "Example Hosting"], …]]}, …]}
```

One service answers for every address. RIPE sends an address that is not in
its registry to the registry that holds it, with a `301` (`8.8.8.8` → ARIN,
`1.1.1.1` → APNIC). The lookup follows up to three hops. It follows only
`https`.

The alternatives, and why the yuno does not use them:

- Not port 43 whois: each registry writes its own text format, and that is
  five parsers to keep.
- Not a GeoIP database: it needs a license and a monthly update on every node.
- Not a third-party API: it sends the addresses of our clients to somebody
  else.

What the yuno reads from the answer:

| Field | From |
|---|---|
| `country` | the `country` of the network. ARIN and LACNIC leave it null. Then it is the address of the registrant: its country field, or the last line of its label (ARIN writes a name there, `United States`, not a code) |
| `org` | the `fn` of the registrant. RIPE and APNIC list the organization (`ORG-…`) and its maintainers (`…-MNT`) as registrant. The organization is the one with the name |
| `net` | the `name` of the network |
| `range` | `startAddress - endAddress` |
| `source` | the registry that answered |
| `looked_up_at` | when |

The yuno never asks about a private, loopback, or link-local address, because
it belongs to no registry. The same test lets the key of the log into the URL
only when the key is an address. The person who made the request wrote that
key.

The stored days are the cache. Before it asks, the run reads the records of
the last `whois_cache_days` days, and takes any answer younger than that. For
a day reported again, these days include the reported day. The records
already hold the top clients of every day, with what the yuno learned about
them. Thus a second store only repeats them. In steady state, a run asks for
the few addresses that it did not see this month. This also keeps the rate
limits of the registries out of the picture.

A lookup never stops the mail. The yuno asks about one address at a time,
each with a client built for it and destroyed after it. A registry can fail
to answer, answer something that is not RDAP, or refuse. Then the yuno writes
`{"error": "…",
"looked_up_at": …}` on that row, a WARNING in the log, and `lookup failed: …`
in the mail. The yuno never takes a failure from the cache: the next run asks
again.

The record tells how the yuno got the names: `"whois": {"enabled": true,
"cached": 7, "looked_up": 3, "failed": 0}`, printed under Sources.

⚠️ **Everything in an RDAP answer is escaped before it goes in the mail**, the
same as the log. The holder of the network writes the registry records.

⚠️ **The body arrives as a gbuffer, not as json.** RDAP answers
`application/rdap+json`, and the http parser turns only `application/json`
into json. The gbuffer belongs to the kw, so the parse takes its own reference.

### 7.4 Who fail2ban banned

On each row of *Top clients* and *Top offenders*, the report tells whether
fail2ban banned that address on the day. Without it, the mail counts probes
and cannot tell whether anybody did anything about them. Also, a jail that
bans nobody looks exactly as healthy as a jail that works:
`fail2ban-client status` answers the same for both. That is how the probe jail
sat blind on two SPA vhosts.

The yuno reads `fail2ban_log_path` and its last rotation, with the same rule as
the web logs (§4): the day of a line is its own timestamp. Debian names the
rotation `fail2ban.log.1`. RHEL rotates with a date (`fail2ban.log-20260906`),
and then the yuno reads the newest uncompressed one.

Only these lines count:

```
2026-09-21 05:46:26,740 fail2ban.actions  [837]: NOTICE  [yuneta-nginx-probe] Ban 35.205.254.119
2026-09-21 05:46:26,801 fail2ban.observer [837]: NOTICE  [yuneta-nginx-probe] Increase Ban 35.205.254.119 (3 # 4d 00:00:00 -> 2026-09-25 05:46:26)
```

`Ban` is a ban. `bantime.increment`
(`tools/fail2ban/install-probe-ban-escalation.sh`) writes `Increase Ban`. It
tells which ban of that address this is, and how long it lasts. That number
shows a scanner that returns. `Restore Ban` (a ban put back when fail2ban
restarts) and `Unban` are not new bans, and the yuno does not count them.

A row gets `"banned": {"bans": 1, "at": "05:46", "jails": ["yuneta-nginx-probe"],
"ban_number": 3, "ban_time": "4d 00:00:00"}`, or `"banned": false`. The mail
prints `banned 05:46 #3 (4d 00:00:00)` or `not banned`.

⚠️ **fail2ban writes the `Ban` line before it applies the ban.** So the line is
there also when the command of the action is not installed, and
`fail2ban-client status` counts that ban too. An ERROR of the same log says it,
one for each action that fails:

```
2026-12-27 03:51:54,618 fail2ban.actions  [723]: ERROR   Failed to execute ban jail 'sshd' action 'nftables' info 'ActionInfo({'ip': '192.0.2.9', …})': Error starting action Jail('sshd')/nftables: 'Script error'
```

The yuno counts them in `fail2ban.failed`, and by jail and action in
`fail2ban.failed_by_jail`. The row of the client gets `"failed": 1`, and the
mail prints `banned 03:51, not applied`. Needs attention names the jail and the
action: *"fail2ban counted bans that it did not apply: an action failed 77 times (jail
sshd, action nftables: 77)"*. The number is of actions, not of bans: a ban with
two actions can fail two times. A failed unban does not count. Up to 7.42.4 the
yuno did not read these lines. Two nodes with no `nft` failed all their bans,
964, and the report did not say it.

⚠️ **`"banned": false` is written only when the log WAS read.** When the yuno
fails to read the log, the rows carry nothing. The record tells why
(`"fail2ban": {"read": false, "error": "cannot open file"}`), with a line in
Needs attention. "Not banned" and "did not look" must never print the same.
RHEL ships the log `root:root 0600`.
`tools/fail2ban/make-fail2ban-log-readable.sh` makes it `root:adm 0640`, as
Debian does.

Needs attention also carries a line when no top offender that probed three
times or more (the `maxretry` of the jail) was banned. Then the jail
probably watches nothing.

⚠️ **A ban lands at the end of a scan, not during it.** A scan is 200-300
requests in two to five seconds, and fail2ban reads the log after nginx wrote
it. Thus the scanner shows in *Top offenders* with its whole count AND
banned. The ban gives time until the scanner returns. The escalation is for
that.

## 8. Persistence

TimeRanger2, one topic.

- Topic `daily_stats`, pkey `date` (`YYYY-MM-DD`), `sf_string_key`, one record
  for each day, a few kilobytes each. `keep_days` bounds it. At every play and
  at the end of every run, the yuno drops the keys that sort before
  `today - keep_days`. An ISO date sorts the same as it reads. That is why the
  key has that shape.

The yuno never stores raw lines.

A day reported two times has two records under the same key, and the newest
one is the answer. Thus you can repeat `report-day` with no delete first: a day
rebuilt after a fix wins.

⚠️ **A run that reads nothing does not replace a run that read something.**
To rebuild a day whose log has already rotated away reads zero lines. To store
that result overwrites a good record with an empty one, silently, because the
newest record is the one that answers. Found when 2026-08-05 was rebuilt on
the 7th: the day was gone from disk, and the report came back empty. Every
visitor of the next day looked new, because the day before held nobody. The
yuno abandons such a run, with a warning in the log, and sends no mail.

⚠️ **To read the newest record, do not use `(from_rowid=1, limit=1, backward=TRUE)`.**
`from_rowid` is a position among the rows that the iterator returns.
`backward` does not change it into a position from the end. Thus that call
gives row 1, the oldest. Ask `tranger2_iterator_size()` for the row count, and
read that rowid forward. With the wrong call, `get-report` answered for ever
with the first version of a day. A run to correct a day changed nothing that
anybody can read. Found when one day was rebuilt two times and the store was
examined.

### 8.5 Visitor fingerprints

The record keeps a fingerprint for each visitor, never the address. The store
lives 400 days. This yuno must not hold a 400-day list of the addresses of the
people who read the site. A fingerprint compares and counts exactly as well.

⚠️ **It is not a security measure.** IPv4 is small enough to walk the whole
space against a plain hash. Where that is important, set `visitor_salt`. Set it
one time and do not change it. A new salt makes all visitors of every earlier
day look like strangers.

### 8.4 What changed

The record carries a `changed` block: the headline numbers of the previous
day, the median of the last seven days, and the numbers of today. That is the
whole reason to keep a history. A number with nothing to compare it to carries
no information.

A day with no history says `days_of_history: 0`, and does not compare with
zero. Compared with zero, the first morning reads as *everything doubled*.

### 8.1 Record shape (version 5)

```json
{
    "date": "2026-08-05",
    "version": 5,
    "node": "node1",
    "generated_at": 1754400000,
    "partial": false,
    "sources": [
        {"file": ".../access.log", "lines": 14321, "kept": 9812,
         "unparsed": 3, "bytes": 3500000, "too_long": 0, "not_utf8": 0}
    ],
    "totals": {"requests": 0, "bytes": 0, "clients": 0,
               "status": {"2xx": 0, "3xx": 0, "4xx": 0, "5xx": 0}},
    "by_hour": [0],
    "visitors": {"count": 71, "past_cap": 0, "full_page": 40, "new": 12,
                 "returning": 59, "compared_days": 30},
    "visitor_keys": ["3f2a9c01b7de"],
    "own_yunos": {"requests": 120, "clients": 6,
                  "top_clients": [{"key": "198.51.100.7", "count": 80}]},
    "by_vhost": {"doc.yuneta.io": {"requests": 0, "bytes": 0, "status": {},
                                   "latency": {}, "latency_summary": {},
                                   "visitors": 0}},
    "other_vhosts": {"names": 2, "requests": 2, "bytes": 20, "status": {"2xx": 2},
                     "past_cap": 0},
    "latency": {"count": 0, "sum": 0.0, "max": 0.0, "buckets": [0]},
    "latency_summary": {"avg": 0.0, "p50": 0.0, "p95": 0.0, "p99": 0.0},
    "top": {"paths": [], "not_found": [], "referrers": [], "agents": [],
            "clients": [{"key": "198.51.100.23", "count": 9,
                         "whois": {"country": "FR", "org": "Example Hosting",
                                   "net": "EXAMPLE-NET-1",
                                   "range": "198.51.100.0 - 198.51.100.255",
                                   "source": "rdap.db.ripe.net",
                                   "looked_up_at": 1790072400}}]},
    "server_errors": [{"host": "", "client": "", "status": 500, "path": "", "hour": 0}],
    "probes": {"requests": 0, "clients": 0, "top_patterns": [], "top_clients": []},
    "whois": {"enabled": true, "cached": 0, "looked_up": 0, "failed": 0},
    "fail2ban": {"enabled": true, "read": true, "bans": 0, "banned_clients": 0,
                 "by_jail": {"yuneta-nginx-probe": 0},
                 "failed": 0, "failed_by_jail": {"sshd": {"nftables": 0}}},
    "errors": {"total": 0, "distinct": 0, "by_signature": [
        {"signature": "", "count": 0, "first": "", "last": "", "sample": ""}
    ]},
    "truncated": [{"counter": "paths", "dropped": 0}],
    "cut_keys": [{"counter": "not_found", "cut": 2}]
}
```

Every `top` row is `{"key": …, "count": …}`. The first `whois_rows` rows of
`top.clients` and `probes.top_clients` also carry `whois` (§7.3), unless the
address is private. Every row of those two tables carries `banned` when the
yuno read the log of fail2ban (§7.4). Version 2 added `whois`. Version 3 added
`banned` and `fail2ban`. Version 4 keeps only the busiest `top_n` vhosts in
`by_vhost`, and added `other_vhosts` and `cut_keys`. Version 5 added
`own_yunos` (§6) and `partial`, which is always `false` in the store (§11).
Version 6 added `failed` and `failed_by_jail` to `fail2ban`, and `failed` to
`banned` (§7.4). An older record is the same without them. `latency`
keeps the raw buckets, so that two days can be added. `latency_summary` is what
a reader looks at. `sources[].lines` is what the file holds, `kept` is what
fell inside the day, and `unparsed` is what the parser did not understand. A
file that the yuno did not read shows `error` in place of the counts, for any
cause: the file is absent, or the reader for it was not built. Every file of
the run is in `sources`, in one form or the other. A report that drops a
source and does not say so reads as a report of everything.

`version` is in the record because the shape will grow. A reader that finds a
version that it does not know says so. It does not guess.

### 8.2 Nothing is silently dropped

- `sources[].unparsed` counts, for each file, the lines that the parser did
  not understand. A parser that quietly skips what it cannot read reports a
  quiet day.
- `sources[].too_long` counts the lines that the reader skipped, and
  `sources[].not_utf8` the lines that it repaired (§5.2). The mail prints both
  on the line of the file, when they are not zero.
- `truncated` lists every cap that the yuno hit, with the counter and the
  number of keys dropped. A cap that is not reported reads as full coverage.
- `cut_keys` tells, for each counter, how many values the yuno cut to the
  length cap of a key (§8.3).

### 8.3 Caps

Counter maps are capped at `max_distinct_keys`. A day under attack can produce
a very large number of distinct paths. With an unbounded map, the report
generator becomes the incident. When a map reaches the cap, it stops accepting
new keys and continues to count the ones that it has. It also adds an entry to
`truncated`.

The default is 50000. One address is enough to fill the maps, because the
visitor chooses the path, the referer, the user agent, and the path that the
error log writes. For example, on a test day of 210000 lines from one
address, each line with its own path, referer, user agent, and error
signature of 512 bytes, the peak memory of the run was 322 MB. With 200000,
the default up to 7.32.13, it was 1134 MB. (The yuno was built with
`CONFIG_DEBUG_TRACK_MEMORY`, so a node uses a little less.) A table of the
mail shows `top_n` rows, and 50000 keys are many more than that needs.

A node that sets `max_distinct_keys` in its configuration keeps its value.
The new default changes nothing there. For example, this batch configuration
keeps the cap of 7.32.13:

```json
"global": {
    "C_WEBSTATS.max_distinct_keys": 200000
}
```

The vhost names have a cap of their own, `max_vhosts` (default 10000). A name
is the Host header, so anybody can invent one, and each name of a run holds
its own latency histogram. No node serves 10000 real names. When the run holds
`max_vhosts` names, a request for a new name is not dropped: it adds to
`other_vhosts` (requests, bytes, status), and `past_cap` counts those
requests. `truncated` says the cut, as for the other maps. For example, with
`"max_vhosts": 5` and seven names:

```json
"other_vhosts": {"names": 1, "requests": 3, "bytes": 30, "status": {"2xx": 3},
                 "past_cap": 2},
"truncated": [{"counter": "by_vhost", "dropped": 2}]
```

The two requests of the names past the cap, and the one of the name past
`top_n`, add up to 3. The mail then says *"At least 2 more names answered"*:
the names past the cap are not kept. Up to 7.32.13, the cap of a run was
`max_distinct_keys`, 200000 names, which is about 300 MB.

The visitors have a cap of their own too, `max_visitors` (default 5000). A
visitor is a person, and the busiest day of our nodes has some hundreds. But
the visitor chooses the address: an IPv6 prefix or a botnet has as many
addresses as it wants. Each visitor of a day is a fingerprint in the record.
The store keeps the record for `keep_days`, and the runs of the next
`new_visitor_days` days read it again. The same number caps the pairs of a
vhost and a visitor in all the vhosts of a run, because the visitor also
chooses the Host header. The yuno does not keep a fetch of a visitor past the
cap. The fetch adds to `visitors.past_cap`, and `truncated` says the cut. The
yuno cannot tell a new visitor past the cap from a visitor that it counted
before, unless it keeps the address. Thus `count` is a floor, and the mail
says *"at least"*. For example, with `"max_visitors": 2`, three visitors, and
a second vhost of the second visitor:

```json
"visitors": {"count": 2, "past_cap": 1, "full_page": 0, "new": 2,
             "returning": 0, "compared_days": 0},
"truncated": [{"counter": "visitors", "dropped": 1},
              {"counter": "visitors_by_vhost", "dropped": 1}]
```

The mail then says *"at least 2 visitors"*. For a busy site, raise the cap in
the batch configuration of the node:

```json
"global": {
    "C_WEBSTATS.max_visitors": 20000
}
```

Up to 7.32.13, the cap of the visitors was `max_distinct_keys` (200000), and
each vhost had its own map of up to 200000 visitors. For example, a day of
2 M lines, each from its own IPv6 address and on one of 10000 names, grew
the run to 701 MB, and the record of the day kept 3 MB of fingerprints. With
the cap, the visitors stop at 5000, and the record keeps 83 KB.

The visitor also chooses how long a key is. Thus a key keeps 512 bytes at
most: a path, a referer, a user agent, and the path of a 5xx in
`server_errors`. A vhost name and a client keep 254 bytes. The yuno cuts a
longer value between two characters and ends it with `…` (U+2026), so a table
that shows the key also shows the cut. `cut_keys` counts the cut values of
each counter. For example, two requests for a path of 606 bytes give:

```json
"top": {"not_found": [{"key": "<the first 507 bytes of the path>…", "count": 2}]},
"cut_keys": [{"counter": "not_found", "cut": 2}]
```

The key is 510 bytes: the path up to the last whole character that fits,
and the mark. Up to 7.32.13, a key kept 4095 bytes. With 200000 keys in each
map, a day of long paths and user agents held gigabytes in the run. To choose
the top rows, the yuno also made a copy of every key, and sorted all of them.
Now it keeps only the `top_n` rows while it reads the map one time.

The maps and the record of a run live only while the run goes. When the run
ends, the record is in the store and in `EV_REPORT_READY`, and the yuno frees
the rest. No command reads them: `get-report` and `preview-report` read the
store. Then the yuno gives the free memory back to the system
(`malloc_trim()` of glibc). A free alone gives it back to malloc only, and
the resident memory (RSS) of the process stays at the peak. For example, a
synthetic day where one address fills every map with keys of 512 bytes, in a
build as on the nodes:

| RSS of the yuno | Before the run | At the peak | After the run |
|---|---|---|---|
| Without `malloc_trim()` | 6 MB | 248 MB | 243 MB |
| With `malloc_trim()` | 6 MB | 248 MB | 6 MB |

The trim takes about 10 ms, one time each run. Up to 7.32.13, the maps
stayed until the next run, a day later. Thus the peak of a day under attack
stayed reserved for a day.

## 9. The report

The report is a mail that a busy person must read every day. Thus it is short,
and it is ordered by what needs a decision.

1. Needs attention: nothing read for the day, 5xx, lines that the parser cannot
   read, a stalled rotation, what fail2ban did not do, a counter that hit its
   cap, and error signatures that were not in the day before. `attention_of()`
   makes the list.
2. What changed: requests, bytes, 4xx, 5xx, probes, p95. Each one shows the
   previous day and the median of the last 7 days, read from `daily_stats`. A
   number with no comparison carries no information.
3. Traffic: for each vhost, for each hour, and the top tables.
4. Errors: signatures with counts and one sample.
5. Probes: count, clients, top offenders.

The body is HTML, self-contained: no image and no external stylesheet. The
styles are inline, because a mail client throws a `<style>` block away.

What needs attention also goes to the log, one ERROR for each thing
(`tell_attention()`, after 7.48.0). The mail has one reader, and a node can have
no mail. `logcenter` has the errors of every yuno, and the deploy center gets
them from it. Only the run of yesterday tells: the one of the schedule,
`analyze-now` and `send-yesterday`. `report-day` is for a person who looks at an
old day, and its faults are not of today. `send-today` has half a day. `reason`
is the name that `logcenter` counts by (`summary_details`), so it has no figure.

⚠️ **The body must be broken into lines.** SMTP allows at most 1000 octets on
each line (RFC 5321), and this report is one single line of 40 KB. A relay has
the right to fold it, and OVH does. It inserts CRLF+space every ~1000 bytes, in
the middle of whatever is there. The first mail from a staging node arrived
with `&Delta;` split into `& Delta;`, a row label that read `cl ients`, a path
that read `ac cess.log`, and a `<td` cut in half. That `<td` stops being a tag
and prints as text in the middle of a table. A newline goes between every pair
of adjacent tags. It can never split a word, because the text of the report
holds no raw `>` after escaping, and HTML collapses the whitespace. The yuno
draws the hour histogram with `div` widths, so the mail asks no server for
anything when it is opened. `emailsender` builds the MIME part from `body`
with `is_html`.

⚠️ **Every IPv4 address of the text is written `[a.b.c.d]`.** The relay of OVH
read `34.140.132.132` as a Spanish phone number and delivered the mail to
nobody (7.25.19). An address attached to a word, a slash, or a dot stays as it
is, because it is a version. A character that only separates stays outside the
brackets:

| In the text | In the mail |
|---|---|
| `client 34.140.132.132.` | `client [34.140.132.132].` |
| `upstream 34.1.2.3:443`, `34.1.2.3: refused`, `client:34.1.2.3` | `upstream [34.1.2.3]:443`, `[34.1.2.3]: refused`, `client:[34.1.2.3]` |
| `range 10.0.0.1-10.0.0.9` | `range [10.0.0.1]-[10.0.0.9]` |
| `::ffff:34.1.2.3`, `64:ff9b::34.1.2.3` | `[::ffff:34.1.2.3]`, `[64:ff9b::34.1.2.3]` (the whole IPv6 address) |
| `Chrome/142.0.0.0`, `nginx-1.25.3.1`, `1.2.3.4-beta`, `12:30:45.123` | unchanged |

Up to 7.25.20 a colon or a dash on either side left the address bare.

⚠️ **Every string that came out of the log is HTML-escaped.** This is not
decoration. The person who made the request writes the path, the referer, and
the user agent. Without escaping, a probe for `/<img src=x onerror=…>` arrives
as live markup inside our own mailbox: the scanned node runs a script on the
reader of the report about the scan. Tested with exactly that request and a
`<script>` user agent through a real run: both come out as `&lt;img` and
`&lt;script`.

A string that is too long for its cell is cut between two characters. Up to
7.32.13, the escape sometimes cut a character in two. Then the body was not valid
UTF-8, and the yuno did not send the mail. A request for a path of quotes
(`/%22%22…`, 6 bytes each when escaped) and accented letters was enough to
stop the mail of the day. `preview-report` answers an error when a body is
not valid UTF-8. Before, it answered success with no body.

The subject carries the verdict of the day, never the same text two times in a
row: `NO DATA`, or `N 5xx, M requests`, or `M requests, N errors`. A subject
that reads the same every morning trains the reader to leave it unopened. That
is the end of a daily report.

⚠️ **No attachment by default.** `emailsender` reads `attachment` as a path in
its own process. If the `emailsender` of the node is reached through the agent
on another node, the path does not exist there. Then the attachment is lost or
wrong. The full JSON stays in TimeRanger2, and you get it with `get-report`.

### 9.1 Silence is a failure

If the yuno parses zero lines for the day, it still sends the mail, and the
subject says so. A report generator that says nothing when it is broken looks
the same as a quiet day. That is exactly how a fail2ban jail sat healthy for
months and banned nobody. The rule from that session applies here: a control
that declares itself healthy is not tested.

For the same reason, `list-sources` exists (§11). It tells which files the yuno
will read, whether each one exists, and whether the yuno can read it. Its
`missing_ok` tells whether a missing file is expected (§3.2). Run it after the
install, and do not assume.

### 9.1.1 A rotation that stopped rotating

Readable is not the same as healthy. A log rotation is two steps: logrotate
renames the file, and the web server reopens it. When the second step is lost,
the server continues to write to the old descriptor. `<path>.1` grows while
`<path>` stays as logrotate created it. Nothing reports it. The server serves,
logrotate exits 0, and this yuno still builds the report, because it reads both
files.

It also does not repair itself. When `<path>` is empty, `notifempty` skips it,
so logrotate never tries the rotation again. One lost signal costs the rest of
the life of the node. It cost eight days on a Rocky 9 test node (23–31 August
2026). Somebody found it when they listed the directory.

The signature needs no history. After a healthy rotation, the server writes the
live file, so its mtime runs ahead of the `.1`. The other way round means that
the reopen was lost. `rotation_stall_minutes` (default 120, `0` disables the
test) is the margin for a site with no traffic since the rotation. On such a
site, neither file moves, and neither is meaningfully newer. The margin keeps
that site from reading as broken.

The yuno reports it in three places, because the three have different readers:

- A `WARNING` in the log, at the moment that the yuno sees it. Operators watch
  the node from there, and the mail is one time each day.
- `stalled_rotations` in the stored record, and a line in Needs attention of
  the mail.
- `list-sources`, which answers error and names both files and the gap. Thus
  the command that an operator runs to test the yuno also tests the rotation.

The yuno does NOT fix it. To send the reopen signal to a web server is not the
work of this yuno. A report generator that restarts services is a different and
worse thing.

### 9.2 Delivery

`required_services: ['emailsender']` in the yuno configuration, then:

```c
hgobj gobj_emailsender = gobj_find_service("emailsender", FALSE);
gobj_send_event(gobj_emailsender, EV_SEND_EMAIL, kw_email, gobj);
```

`kw_email` carries `to`, `subject`, `body`, `is_html`. `logcenter` already uses
this path. The body goes as a string, not as a `gbuffer`. `emailsender`
changes a `gbuffer` into `body` in any case, and a string does not touch the kw
auto-decref trap.

If the link to `emailsender` is down, the mail waits in memory (`jn_mails`) and
goes at the `EV_ON_OPEN` of the link. Up to 10 mails wait, and they go in order.
A WARNING says each mail that starts to wait, and each one that is lost: the
oldest of more than 10, and the ones that wait when the yuno pauses. Up to
7.42.4 the yuno did not look at the answer of `emailsender`, and the mail was
lost.

The yuno subscribes to the `EV_ON_OPEN` of the link, only while mails wait. The
lookup client of `ST_LOOKING_UP` publishes `EV_ON_OPEN` too, so the action looks
at `src`.

The report of a finished day is in `daily_stats` in any case. Thus you can send
a lost mail again with `report-day report_date=… send=1`.

## 10. The nginx side

`$request_time` and `$upstream_response_time` are added at the end, with the
same discipline as `$host`: everything before them stays the same, byte for
byte.

```nginx
log_format vhost '$remote_addr - $remote_user [$time_local] "$request" '
                 '$status $body_bytes_sent "$http_referer" "$http_user_agent" '
                 '"$host" $request_time "$upstream_response_time"';
```

- `$upstream_response_time` is quoted. It is `-` with no upstream, and a list
  (`0.001, 0.002`, or `0.001 : 0.002` with an internal redirect) with more than
  one upstream. Without quotes, it breaks the field count.
- `$request_time` is a plain number and needs no quotes.
- The quote count goes 6 → 8 → 10. Thus you can read the generation of a line
  at a glance, and so can the parser.

`log_not_found off` in the `http` block keeps the error log for the errors of
the server. Without it, each file that a robot asks for and does not exist is an
`[error]` line too, with a name of its own. The report then has new errors every
day, and the real one is among them. The 404 stays in the access log. The
packages write the line in the `nginx.conf` of a first install (after 7.48.0).

Rollout. The configurations are not in this repo. An operations repo owns each
one, and its own `deploy-conf.sh` uploads it. Thus the next upload overwrites a
configuration edited in place on a node. The company server and the
`yuneta.io` root are in the ops repo of the company, on branch `master`. The
domains of each application are in the repo of that application, one for each
node. To roll out:

1. Patch the repo and the node in the same session, and `diff` them.
2. Run `nginx -t` before the reload.
3. On the company server, take a `curl` picture of the other domains before
   and after. A reload there also touches Keycloak, code, doc, and www.

Until a node is updated, its lines have 8 quotes, and the latency block of the
report of that node is empty. That is expected. The report says it, and does
not show zeros.

## 11. Commands

| Command | What it does |
|---|---|
| `analyze-now` | build the report of yesterday, now |
| `send-yesterday` | build the report of yesterday and mail it, whatever `send_email` says |
| `send-today` | build the report of today, from midnight until now, and mail it, whatever `send_email` says. It is not stored |
| `report-day report_date=YYYY-MM-DD [send=1]` | build again any day that is still on disk. Sends only with `send=1` |
| `get-report report_date=YYYY-MM-DD` | the stored aggregate record, newest version of that day |
| `list-reports` | the dates held in `daily_stats` |
| `list-sources` | the files that it will read, whether each is readable now, whether a missing one is expected (`missing_ok`, §3.2), and whether any rotation is stalled (answers error if one is) |
| `preview-report report_date=YYYY-MM-DD` | the mail body of a stored day, as HTML, without sending it |

To see how the day goes, run `send-today`. For example:

```bash
ycommand -c 'command-yuno yuno_role=webstats service=webstats command=send-today'
```

The subject of the mail says *"(so far)"*, and the mail says the hour that it
reaches. The yuno does not store this report: the store holds whole days, and
the daily run of the next morning makes the one of today.

⚠️ **The day parameter is `report_date`, not `date`.** `command-yuno` gives its
WHOLE kw to the node query that selects the yuno. Thus a parameter with the
name of a field of the yuno record becomes a filter on that field. The yuno
record has a `date` (when it was created). Thus `command-yuno id=91 command=report-day
date=2026-08-05` matches no yuno and answers "Yuno not found". It names the
yuno, never the parameter. This is the documented `id=` collision, and it is
not limited to `id`. Before you name a parameter, read the columns of
`list-yunos`. The handlers still read a plain `date` as a fallback, for a
caller that reaches the gclass directly.

## 12. Trace levels

| Level | Shows |
|---|---|
| `read` | file opened, chunks, lines, EOF |
| `parse` | lines the parser rejected, with the line |
| `report` | the built report before it is handed to `emailsender` |
| `whois` | each RDAP request (url) and the status of each answer |

`parse` is the important level. It is the only way to see a format change that
the parser silently tolerates.

## 13. Phases

Done: the pipeline and every aggregate of section 7. That is the tolerant
parser of the three generations, totals, the counters for each hour and each
vhost, the tops, all 5xx whole, the probes, the latency histogram with its
percentiles, and the error signatures. The record reports the caps and the
unparsed lines.

Tested against a log of ten lines, built to hit each case:

- The three generations of format.
- A query string that the parser must cut off the path.
- A probe answered with 200 on a SPA vhost.
- A client of `internal_networks`.
- A malformed line, and lines of two other days.
- Two `connect() failed` lines with different pid, connection, and client,
  which must fold into one signature.

It counted 8 requests of 9 kept from 10 lines, 5 distinct clients of 6, the
2xx/4xx/5xx split, 2 probes from 2 clients, and 2 signatures from 3 error
lines. No error, no warning, no leak on shutdown.

Store, done: the `daily_stats` topic, the pruning by `keep_days`, the
`changed` block against the previous day and the median of the week, and
`get-report` / `list-reports` on top of it.

Tested under a real agent on the dev node, against the 126861 lines of its own
access.log. Three days were built with `report-day`, listed by `list-reports`,
and read back by `get-report`. One day was built a second time, to prove that
the newest version wins and that the rebuild finds its two days of history.
Orderly shutdown with no error and no leak.

Report, done: the HTML body of section 9, ordered by what needs a decision,
and the subject that gives the verdict of the day. `preview-report` shows the
body of a stored day and sends nothing. Thus you can look at a change to the
report before it reaches a mailbox.

`report-day` refuses a day older than `keep_days`. It does not read the logs
and write a record that the pruning of that same run then drops. To do the work
and throw it away is worse than to say no. The command answered
*"reading the logs"*, the mail arrived, and then `get-report` said that the day
did not exist. Found when somebody asked for a day from January.

Phase 1 is complete. Phase 2 is what is left (§13 below).

Not done, by design: the mail carries no attachment (§9). The store keeps only
the top of each counter, so *"new error signature"* means *not among the
top signatures of yesterday*.

Phase 2:

- gzip, to rebuild any of the 30 days on disk. Needs zlib in `outputs_ext`.
- One mail for the five nodes, assembled in controlcenter, in place of five.
  With five daily mails, soon nobody reads any of them.
- An immediate alarm on a 5xx burst, so that nobody waits for the daily mail.
- A view in the agent SPA over `get-report`.

## 14. Open questions

- The retention of `keep_days=400` is for year-over-year comparison. It is a
  guess until we see the record size on a busy node.
- The probe pattern list is in two places: here, and in the fail2ban filter
  that the packagers write. The two will drift apart. A single source in
  `tools/` is a good later change.
