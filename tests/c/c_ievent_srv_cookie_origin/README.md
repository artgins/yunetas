# c_ievent_srv_cookie_origin test

Tests the `Origin` of the websocket upgrade whose cookie `C_IEVENT_SRV`
(`kernel/c/root-linux/src/c_ievent_srv.c`) takes as the jwt of an identity
card.

A card with no `jwt` gets its token from the `access_token` cookie of the
upgrade (the BFF's cookie). A browser sends that cookie whatever page opens
the websocket, an upgrade has no CORS preflight, and `SameSite=Strict` says
same SITE: a page of a sibling subdomain sends it too. So the gate takes the
cookie only when the `Origin` of the upgrade is allowed: one of its
`allowed_origins`, or, with none, one of the yuno's `allowed_origins`, or,
with both empty, its own host (`https://` and the host name of the `Host`
header at any port, or `http://` and it on a connection that is not TLS).

One yuno holds both sides. Three gates of `C_IEVENT_SRV`: `gate_default` on
`ws://127.0.0.1:7896` with no `allowed_origins`, `gate_list` on
`ws://127.0.0.1:7899` with `["https://app.example.com", "null"]`, and
`gate_tls` on `wss://127.0.0.1:7900` with none (the certificate of
`/yuneta/agent/certs/localhost.crt`, as the `c_tcps` tests). Raw clients
(`C_IOGATE` -> `C_CHANNEL` -> `C_PROT_RAW` -> `C_TCP`) play a browser by
hand, one at a time: the upgrade of the case (its `Host`, its `Origin`,
`Cookie: theme=dark; access_token=tester; refresh_token=other`), then the
identity card in a masked text frame, then the `EV_IDENTITY_CARD_ACK` is
read. The authentication of `main.c` takes the jwt as the user: `tester` is
the cookie's, `carduser` the card's own.

| # | Gate | `Host` | `Origin` | Card `jwt` | Result |
|---|---|---|---|---|---|
| 0 | default | `node.example.com:7896` | `https://node.example.com` | none | session as `tester` (the SPA on 443, the gate on another port) |
| 1 | default | same | `http://NODE.example.com:5174` | none | session as `tester` (not TLS; a host has no case) |
| 2 | default | same | no header | none | refused |
| 3 | default | same | `null` | none | refused |
| 4 | default | same | `https://evil.example.com` | none | refused (a sibling subdomain) |
| 5 | default | same | `https://node.example.com.evil.com` | none | refused |
| 6 | default | same | `https://node.example.com`, twice | none | refused |
| 7 | default | same | `https://node.example.com:80@evil.example.com` | none | refused |
| 8 | default | same | `https://evil.example.com` | `carduser` | session as `carduser`: the cookie is not used |
| 9 | default | `127.0.0.1:7896` | `127.0.0.1:40000`, no cookie | `carduser` | session as `carduser` (what a `C_WEBSOCKET` client sends) |
| 10 | default | `[::1]:7896` | `https://[::1]` | none | session as `tester` |
| 11 | default | same | `https://[::1]x80` | none | refused: what follows the host is not a port |
| 12 | list | `node.example.com:7899` | `https://app.example.com` | none | session as `tester` |
| 13 | list | same | `https://node.example.com` | none | refused: the list is all there is |
| 14 | list | same | `https://app.example.com:8443` | none | refused |
| 15 | list | same | `null` | none | refused, also when listed |
| 16 | tls | `node.example.com:7900` | `https://node.example.com` | none | session as `tester` |
| 17 | tls | same | `http://node.example.com:5174` | none | refused: on TLS the gate's own host is `https://` only |

A card with no token at all, neither a `jwt` nor a cookie, has only the
address of its peer, `127.0.0.1`. The gate writes in its attribute
`foreign_page` if a page of another web opened the websocket, and the
authentication of `main.c` refuses that one, as `C_AUTHZ` does (its half is
`tests/c/authz_login`, case 19). These cards send no cookie:

| # | Gate | `Host` | `Origin` | Result |
|---|---|---|---|---|
| 18 | default | `127.0.0.1:7896` | `https://evil.example.com` | foreign |
| 19 | default | same | `null` | foreign |
| 20 | default | `evil.example.com:7896` | `http://evil.example.com:7896` | foreign: DNS rebinding |
| 21 | default | `127.0.0.1.evil.com:7896` | `http://127.0.0.1.evil.com` | foreign |
| 22 | default | `localhost.evil.com:7896` | `http://localhost.evil.com` | foreign |
| 23 | default | `localhost:7896` | `http://localhost:5174` | session: a page of this machine |
| 24 | default | `127.0.0.1:7896` | `127.0.0.1:40000` | session: a yuno sends its sockname |
| 25 | default | same | no header | session |
| 26 | list | `127.0.0.1:7899` | `https://app.example.com` | session |
| 27 | list | same | `http://127.0.0.1:5174` | foreign: the list is all there is |

Red against 7.34.57: the six foreign cards open a session.

Each refusal is a negative `EV_IDENTITY_CARD_ACK` whose `comment` is
*"Origin not allowed to use the session cookie"*, no session, and ONE
warning, in the order of the cases (strict FIFO, 11 of them): *"Identity card
refused: the Origin of the upgrade is not allowed to use the session
cookie"*, of the `Auth` msgset, with the `peername`, capped. The
authentication is not asked for the eleven refused cookies, and
`access_token=tester` is written to no log line.

## The twin: the list of the yuno

`test_c_ievent_srv_cookie_origin_yuno` is the same sources built with
`TEST_YUNO_ALLOWED_ORIGINS` and ports of its own (7901, 7902, 7903): the
yuno's config has `"yuno": {"allowed_origins": ["https://yuno.example.com"]}`,
the key a batch sets when the tree of the gates is compiled into the yuno (a
gate is not a service, so a `global` key does not reach it).

| # | Gate | `Origin` | Result |
|---|---|---|---|
| 0 | default | `https://yuno.example.com` | session as `tester`: a gate with no list reads the yuno's |
| 1 | default | `https://node.example.com` (its own host) | refused: the list is all there is |
| 2 | list | `https://app.example.com` | session as `tester` |
| 3 | list | `https://yuno.example.com` | refused: a gate with its list does not read the yuno's |

Two warnings, two authentications.

Red against 7.33.0 (`c_websocket.c` passed up only the cookie and
`c_ievent_srv.c` took it from any upgrade): the eighteen cards open a
session, the eleven of an `Origin` that is not allowed as `tester`.

## Run

```bash
ctest -R test_c_ievent_srv_cookie_origin --output-on-failure --test-dir build
```
