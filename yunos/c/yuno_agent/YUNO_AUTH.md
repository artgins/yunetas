# Authentication, authorization, and TLS

This document covers the three intertwined operational concerns nobody can
afford to misunderstand on a Yuneta host: **who is calling** (authn),
**what they can do** (authz), and **the TLS that protects the wire**.

Sibling to [`YUNO_LIFECYCLE.md`](YUNO_LIFECYCLE.md), [`DEBUGGING.md`](DEBUGGING.md),
[`IPC.md`](IPC.md), [`REALMS.md`](REALMS.md), [`SCAFFOLDING.md`](SCAFFOLDING.md).

> ⚠️ **Read §4.5 and §8.3 before assuming anything about authz enforcement.**
> The per-command authz check is **re-armed but gated** in the framework
> ([`kernel/c/gobj-c/src/command_parser.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/command_parser.c)). It runs only when the yuno
> sets the `enable_command_authz` attr TRUE. **By default it is OFF**, so a
> stock deployment is still authenticated-but-not-authorized at the command
> boundary. This is the difference from the old "commented out" state: the `SDF_AUTHZ_X`
> flag is now **consulted** — turning the gate on enforces every `pm_*`/authz
> declaration without a code change. The subscription authz (`EVF_AUTHZ_SUBSCRIBE`)
> is re-armed the same way since 7.25.5, behind its own gate
> `enable_subscription_authz`, also OFF by default (§4.6). `EVF_AUTHZ_INJECT` is
> still unenforced (§8.4).

---

## 1. Mental model

Three independent pieces, often confused:

```
  ┌─────────────────────────────────────────────────────────────────┐
  │  authentication = "who is calling"                              │
  │     (the auth_bff yuno + Keycloak + JWT in an HttpOnly cookie)  │
  └────────────────────────────────────────────────┬────────────────┘
                                                   │
                                                   ▼
  ┌─────────────────────────────────────────────────────────────────┐
  │  authorization = "is the caller allowed to do X"                │
  │     (C_AUTHZ gclass + authzs treedb + pm_* schemas)             │
  │     ⚠️  Per-command check is GATED OFF by default               │
  │         (enable_command_authz; see §4.5, §8.3)                  │
  └────────────────────────────────────────────────┬────────────────┘
                                                   │
                                                   ▼
  ┌─────────────────────────────────────────────────────────────────┐
  │  TLS = "the bytes on the wire are confidential"                 │
  │     (ytls + cert_sync_* on the agent + reload-certs broadcast)  │
  └─────────────────────────────────────────────────────────────────┘
```

End-to-end request flow on a real production yuno:

![OIDC/PKCE auth sequence. Login (PKCE): the browser computes a verifier and challenge, redirects to Keycloak, gets a code, and posts it with the verifier to auth_bff. auth_bff exchanges it server-to-server for tokens and sets an HttpOnly cookie. Per request: the browser opens a WebSocket that carries the cookie. C_IEVENT_SRV gives it to C_AUTHZ, which verifies the JWT through JWKS and extracts the username. The per-command authz check then runs only if the yuno has enable_command_authz set, which is off by default. If it is off, the handler runs anyway.](../../../docs/doc.yuneta.io/_static/auth_flow.svg)

The same flow in text:

```
   browser SPA
        │
        │  1. POST /auth/login  →  auth_bff  →  Keycloak  → tokens
        │  2. Set-Cookie: access_token (HttpOnly, Secure, SameSite=Strict,
        │     Domain=hostname.tld)
        │
        ▼
   WS upgrade to backend yuno (any port on same Domain)
        │ Cookie header carries access_token
        │
        ▼
   C_PROT_WEBSOCKET  →  C_IEVENT_SRV
        │
        │  3. C_IEVENT_SRV pulls the cookie, hands it to C_AUTHZ
        │
        ▼
   C_AUTHZ
        │
        │  4. libjwt verifies signature (JWKS)
        │     + checks claims (issuer, exp, and azp with
        │       accepted_clients)
        │  5. extracts username → writes __username__ to the source gobj
        │
        ▼
   command dispatch (gobj_command)
        │
        │  6. ⚠️ The pm_* / SDF_AUTHZ_X check fires here ONLY if the yuno has
        │     enable_command_authz = TRUE (off by default). When off, the
        │     handler runs whether or not the user has the authz.
        │
        ▼
   the handler (cmd_run_yuno, cmd_list_yunos, …)
```

---

## 2. The `auth_bff` yuno — authentication

A standalone Yuneta yuno that runs the [`C_AUTH_BFF`](#gclass-c-auth-bff) kernel gclass. It is
the **only** thing on the system that talks [OAuth2](https://oauth.net/2/) to the IdP. The SPA
never sees a token. It only carries the cookie.

:::{tip} Writing the GUI side? Watch the exchange run.
[**The login, gobj by gobj**](https://doc.yuneta.io/login-flow) draws this
dialogue as a running graph of the real gobjs — which event travels from
`C_AUTH_BFF` to `C_TASK` to `C_PROT_HTTP_CL` and back — with the browser's
cookie jar and the client FSM updating at every step. Five scenarios: login,
restore, silent refresh, **transient failure** and logout. It carries the
checklist that a new GUI must implement. This chapter is the prose behind it.
:::

### 2.1 Why a BFF (and not the SPA talking to Keycloak)

Tokens live in **HttpOnly cookies** (a cookie is not scoped by port). JavaScript
cannot read them, and XSS attacks cannot extract them. The SPA only knows
"am I authenticated" by the response code of API calls. Yuneta deployments
require it.

### 2.2 The endpoints

Implemented in [`kernel/c/root-linux/src/c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c). URL dispatcher at
[`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c).

| Endpoint           | Method | Purpose                                              | Sets cookies?       |
|--------------------|--------|------------------------------------------------------|---------------------|
| `/auth/login`      | POST   | Username/password (Resource Owner Password Credentials grant). An IdP answer with no refresh_token clears the refresh_token cookie and answers no `refresh_expires_in`: the session cannot be refreshed (a WARNING says it, once per process). A `429` of the IdP is `429 auth_rate_limited` with the IdP's `Retry-After` when it is delay-seconds (1 to 10 digits) or a real HTTP-date (passed on as IMF-fixdate) | yes              |
| `/auth/callback`   | POST   | PKCE code exchange (authorization_code grant). No refresh_token in the answer: as `/auth/login`. The `redirect_uri` must be one that `allowed_redirect_uri` allows (§2.5), else `400 redirect_uri_not_allowed` | yes                 |
| `/auth/refresh`    | POST   | Reads refresh_token cookie, gets new access_token. Answers with the identity too (`username`, `email`) — the tokens are httpOnly, so it is the only way a reloaded SPA learns who it is. An IdP answer with no new refresh_token sends no `Set-Cookie` for it: the browser keeps its own (RFC 6749 §6), and the answer has no `refresh_expires_in`. A refresh_token cookie whose name and value pass 4096 bytes (4084 bytes of value or more): `400 token_too_large` | yes |
| `/auth/logout`     | POST   | Calls IdP `end_session_endpoint`, clears cookies. With no refresh_token cookie (a session opened without one) it does not call the IdP and only clears the cookies, if the request carries the access_token cookie. With no cookie at all, it answers `200` with no `Set-Cookie`, so a cross-site form cannot log a user out. A logout served (a cookie, and the SPA's `Origin`) ends in the browser whatever fails: every answer to it clears the cookies, its errors too (`400 token_too_large` for a refresh_token cookie of 4084 bytes of value or more, `500`, `502`, `503`, `504`), a cut connection sends the end-session once more (idempotent, and not sending it leaves the session open at the IdP), and all of it ends within `idp_logout_timeout_ms` (§2.6) | yes (Max-Age=0)     |
| `/auth/token`      | POST   | **Opt-in.** Returns the access_token to JS (multi-backend forwarding). An access_token cookie whose name and value pass 4096 bytes: `400 token_too_large` | no |
| `OPTIONS *`        | OPTIONS | CORS preflight                                       | no                  |

**The Origin of a request.** `/auth/login`, `/auth/callback`,
`/auth/refresh`, a `/auth/logout` with a cookie and `/auth/token` read or
change the session, so they are served only to the SPA's origin, else
`403 origin_not_allowed` with no call to the IdP. With `allowed_origin` set,
the `Origin` must be exactly it. With `allowed_origin` empty, the BFF
serves its own origin only: the `Origin` must be `https://` and the `Host`
of the request, or `http://` and it on a connection that is not TLS (behind a
proxy that ends TLS the BFF cannot tell the scheme of the browser, so only
`allowed_origin` pins it there), and `/auth/token` is refused. A proxy in
front must pass the `Host` on with its port (nginx: `proxy_set_header Host
$http_host;`, not `$host`). A missing `Origin`, `null`, a sibling subdomain,
another port, a prefix of the allowed one or a `Host` that is a list: `403`. The cookies
are `SameSite=Strict`, but that says same SITE, not same origin: a sibling
subdomain sends them too, and a `POST` with no body needs no CORS
preflight. The error says the `Origin` received and the one allowed:

```
403 {"success": false, "error_code": "origin_not_allowed",
     "error": "Origin 'http://localhost:5173' not allowed for /auth/logout: allowed_origin is 'https://app.example.com'"}
```

Behind a development proxy (the vite dev server of `gui_treedb`), the
`Origin` is the dev server's: set the dev BFF's `allowed_origin` to it
(`"allowed_origin": "http://localhost:5173"`), or make the proxy rewrite
`Origin` (see the guide, *Development behind a proxy*).

#### `/auth/token` — multi-backend identity-card forwarding (opt-in)

By default the SPA never sees a raw token: tokens live only in
HttpOnly cookies scoped to the BFF host, so they cannot be forwarded to a
backend on a **different** host. When a single SPA must open WebSockets to
Yuneta backends on *other* hosts, for example the `gui_treedb` browser served
at `artgins.ytreedb.com` that connects to `wss://app.example.com:1602`, or
the Monitor workspace of `gui_agent` that talks to a node's agent directly
(`wss://agent.example.com:1993`), it forwards the access_token itself in the
`C_IEVENT_CLI` identity_card `jwt` field. The remote `C_IEVENT_SRV` accepts an identity-card JWT with priority
over the (absent) cookie, and `C_AUTHZ` validates it against the issuer JWKS
exactly as a cookie token — so each remote backend must have the issuer's
JWKS in its config (`Authz.jwks`) and a role for the target service.

`POST /auth/token` (reads the `access_token` cookie, sent same-origin by the
browser, and returns it in the body: `{success, access_token}`) is the only
way the SPA obtains that token. It is a **deliberate, opt-in relaxation**
and is disabled by default. Two guards keep it safe:

- **`expose_access_token`** attr (default `false`) — when off, the endpoint
  is invisible (`404 unknown_endpoint`), so every other BFF keeps tokens
  unreadable by JS. Enable it **only** on the BFF whose SPA needs forwarding.
- **Origin pinning (fail-closed)** — even when enabled, the token is emitted
  only when the request `Origin` matches `allowed_origin` exactly. If that
  origin is unset or does not match, the BFF answers `403 origin_not_allowed`
  and never the token. To expose the token you therefore *must* pin the
  single SPA origin that can read it.

Residual risk: an XSS on **the pinned origin itself** can read the token,
because it is then same-origin. Reduce the risk with a short access_token TTL
and a strict CSP on that SPA. Keep the flag off on every BFF that does not
need it.

### 2.3 PKCE authorization-code flow

[`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c). The flow:

1. SPA generates `code_verifier`, derives `code_challenge`, redirects to
   IdP `/auth` with the challenge.
2. IdP redirects back with `code`.
3. SPA POSTs `{code, code_verifier, redirect_uri}` to `/auth/callback`.
4. BFF checks that `allowed_redirect_uri` allows the `redirect_uri` (§2.5)
   ([`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)).
5. BFF calls IdP `/token` with `grant_type=authorization_code` +
   `code_verifier` ([`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)).
6. The tokens arrive. BFF writes them as HttpOnly cookies
   ([`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)).
   The answer is data of a peer: a token that is not a string is refused
   (`502 auth_unexpected_error`, a WARNING naming its type and the WARNING
   *"👤BFF IdP answer refused"* of the 502, no ERROR), a body that is not a
   JSON object (empty, not JSON, `[1, 2]`) is refused the same way as
   `502 auth_empty_response`, an answer the HTTP client refused (a body over
   1 MB, headers over 64 KB, one that breaks the protocol) is
   `502 auth_unexpected_error` naming which, and a lifetime that is not a JSON integer
   or the text of one gets its default, with a WARNING naming the value. A lifetime of 0 (Keycloak's offline token) is
   a token with no expiry: its cookie gets no `Max-Age`.

State and nonce are the SPA's responsibility — the BFF does not generate
them.

### 2.4 The cookies

Built in [`make_set_cookie()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c#L1436) at [`c_auth_bff.c:1436`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c#L1436):

```
Set-Cookie: access_token=<jwt>; Max-Age=<expires_in>;
            Path=/; HttpOnly; Secure; SameSite=Strict[; Domain=<cookie_domain>]
```

- `HttpOnly` ([`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)) — JS cannot read.
- `Secure` — HTTPS only.
- `SameSite=Strict` — no cross-site CSRF.
- `Path=/` — sent with all requests to the origin.
- `Domain` ([`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)) — `cookie_domain`, written only
  when that attr is set and the request's `Host` (without its port) is that
  domain or a subdomain of it. On a mismatch, or on a request with no `Host`,
  the BFF omits it and logs a WARNING, and the cookie binds to the exact host. `Domain` extends the cookie
  to the subdomains, but it is not what carries it to another port. A cookie is
  not scoped by port, so a cookie set by the BFF on port 1801 is sent with the
  WebSocket upgrade to ports 1600 / 1800 / etc of the same host name in any
  case.
- `Max-Age` — `expires_in` for access, `refresh_expires_in` for refresh.
  A lifetime of 0 is a token with no expiry, and its cookie has no
  `Max-Age` (a cookie of the browser session): `Max-Age=0` deletes a cookie
  on arrival. Example of a Keycloak offline token
  (`"refresh_expires_in": 0`):
  `Set-Cookie: refresh_token=<jwt>; Path=/; HttpOnly; Secure; SameSite=Strict`.

Logout clears both with `Max-Age=0`, with a refresh_token cookie (whatever the IdP does, its errors included) or, without one, with the access_token cookie of a same-site request ([`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)).

### 2.5 The OIDC config: `issuer` + (optional) explicit endpoints

`attrs_table` at [`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c):

| Attribute              | Status              | Purpose                                              |
|------------------------|---------------------|------------------------------------------------------|
| `issuer`               | preferred           | OIDC issuer URL, for example `https://auth.example.com/realms/foo/`. Triggers discovery via `/.well-known/openid-configuration`. |
| `issuers`              | failover            | Issuer URLs of the same realm on two or more IdPs, in order of preference. Replaces `issuer`. See §2.7. |
| `token_endpoint`       | explicit override   | Bypass discovery. force the token URL.               |
| `end_session_endpoint` | explicit override   | Same, for logout.                                    |
| `client_id`            | required            | OAuth2 client id. The tokens that the BFF gets carry it as their `azp`, and the `accepted_clients` of a yuno can ask for it (see §3.4). |
| `client_secret`        | optional            | Empty for public clients with PKCE.                  |
| `redirect_uri`         | per-request         | From the callback request body.                      |
| `allowed_origin`       | recommended         | The SPA's origin (`https://app.example.com`): the CORS origin, and the only `Origin` served (see §2.2). It is what pins the scheme. Empty: no CORS, and the `Origin` must be the BFF's own (`https://` and the `Host`, or `http://` and it on a connection that is not TLS). `/auth/token` is refused. |
| `allowed_redirect_uri` | optional            | The `redirect_uri` that a `/auth/callback` can have: exactly it, or, when it ends with `/` after a scheme and a host (`https://app.example.com/app/`), one that starts with it and whose rest is a path and query in it (visible ASCII, no `\`, no `#`, no `.`, `..` or empty segment, also before a `;`, the last can be empty, and no `%XX` in the path of `.`, `/`, `\`, `;`, `?`, `#`, `%` or a byte out of visible ASCII: `.../app/..;/x` and `.../app/..%2Fx` are refused, `.../app/a%41;v=1` is not). `https://app.example.com.evil.com/` and `https://app.example.com@evil/` never pass `https://app.example.com/`. Empty: not checked, so set it whenever the BFF serves `/auth/callback`. |
| `cookie_domain`        | optional            | Domain attribute for cookies (no port). Empty: host-only cookies. See §2.4. |
| `idp_timeout_ms`       | default `30000`     | Bounds the IdP **round-trip once connected** (`C_TASK`'s `exec_timeout`). On expiry the browser gets 504. |
| `idp_connect_timeout_ms` | default `30000`   | Bounds the **wait to connect** to the IdP. See §2.6.  |
| `idp_logout_timeout_ms` | default `10000`    | Bounds the **whole of a logout**. See §2.6.           |
| `idp_failover_connect_ms` | default `4000`   | With `issuers`: the wait to connect before a login goes to the next IdP. The discovery of the first IdP at the start also uses it. See §2.7. |
| `idp_failover_response_ms` | default `5000`  | With `issuers`: the wait for the answer before a login goes to the next IdP, when that IdP is up. The discovery that a login waits for, and the discovery at the start, also use it. See §2.7. |
| `idp_down_retry_ms`    | default `60000`     | With `issuers`: the time the logins skip an IdP that failed one. See §2.7. |
| `browser_max_body_size` | default `16384`    | Largest body of a browser's request, in bytes. A longer one gets `413`. See §2.8. |
| `browser_timeout_request` | default `10000`  | Milliseconds a browser's request has to arrive whole. A late one gets `408`. See §2.8. |
| `browser_timeout_inactivity` | default `75`  | SECONDS a browser's connection stays open with nothing received. See §2.8. |

Discovery requires BOTH endpoints in the issuer's document: without
`end_session_endpoint` it fails. Auth0 does not publish one (it has its own
`/v2/logout`) and some Cognito setups omit it, so for them set both explicit
endpoints, which skips discovery. Keycloak and Authentik publish both.

```json
"kw": {
    "token_endpoint": "https://example.auth0.com/oauth/token",
    "end_session_endpoint": "https://example.auth0.com/v2/logout",
    "client_id": "my-spa"
}
```

The 2026-04-30 migration unified everything under `issuer` + (optional)
explicit endpoints. The legacy Keycloak `idp_url` + `realm` pair was
deprecated then and **removed** after 7.5.4 — configure `issuer` (or the
explicit `token_endpoint` + `end_session_endpoint`) only.

### 2.6 When the IdP is unreachable (a node immediately after a reboot)

The yuno starts before the network is usable, so the first OIDC discovery
fails. Since 7.9.1 that failure is bounded and recoverable. Before 7.9.1 the
login hung forever and wrote nothing to the log.

Three different things are timed, and conflating them is a bug:

- **`idp_timeout_ms`** — the round-trip once connected. This is `C_TASK`'s
  `exec_timeout`, and it only covers the action: it is armed inside
  `execute_action`, which runs only once the channel is connected
  (`c_task.c`, `mt_start`).
- **`idp_connect_timeout_ms`** — the wait to *connect*. Nothing else covers
  it: while the IdP is unreachable the task sits waiting for a connection that
  never arrives, unarmed and unbounded, so it never publishes `EV_END_TASK`,
  `discovery_done` stays FALSE, and every browser request queues behind it.
- **`idp_logout_timeout_ms`** — the whole of a logout. A SPA waits 15 s
  (`BFF_TIMEOUT_MS`), and the two above are 30 s each. So, without this
  timeout and with the IdP down, the answer that clears the cookies reaches
  nobody. This one is a second
  `C_TIMER`, armed once when the turn of the logout comes (a logout behind
  an earlier request of its connection waits for that request first, which a
  browser never does): it goes on across the connection opening, the resend
  of the end-session and the discovery the logout waits behind. On expiry it
  ends what the logout is waiting for, by the same path as the connect
  watchdog: its task (504), or the discovery (502, and every request queued).
  Its `cause` in the ERROR is `idp_logout_timeout_ms: the logout did not end
  in its time`.

```json
{"idp_logout_timeout_ms": 10000}
```

`C_AUTH_BFF` arms its own `C_TIMER` for the connect gap and disarms it in
`ac_on_open` the moment the outbound connects, so the two never time the same
thing twice. On expiry it fails the task through `C_TASK`'s own path
(`EV_TIMEOUT` → `stop_task(-2)`), which yields:

| Situation | Answer to the browser |
|---|---|
| discovery never completed | **502** `auth_service_unavailable` |
| IdP connected but silent | **504** `auth_timeout` |

A failed discovery is **not** terminal: `process_next` re-arms it on the next
request, so recovery rides on a retry — there is nothing to poll for, the
endpoints are only needed at login. What an operator sees in the log is one
ERROR for the cause of the failure: *"OIDC discovery: IdP did not answer in
time"*, with its `cause` (`idp_connect_timeout_ms: the IdP could not be
reached`, or `idp_timeout_ms: the IdP did not answer`), `connected` and
`tcp_state` (what the outbound to the IdP was when the timeout fired, or when
the task ended by `idp_timeout_ms`: connected, and its `C_TCP` in
`ST_CONNECTED`), and the number of requests `queued`. Then an INFO says how
many queued requests are answered, and each one answered 502 adds its own
ERROR (*"BFF server error"*, `auth_service_unavailable`): with three logins
queued, one ERROR, one INFO and three ERRORs. A request whose own task times
out is the same: one ERROR for the cause (*"BFF IdP outbound watchdog
fired"*, with its `cause`, `connected` and `tcp_state`) and the ERROR of its
504. `idp_timeouts` counts both.

**The SPA side matters as much.** A `502 auth_service_unavailable` on
`/auth/refresh` is a failure of the TRANSPORT and says nothing about the
user's credentials, so a client must retry with backoff and **keep the
session**, never log the user out. Reading `data.success` while ignoring the
HTTP status is the mistake that turns a node reboot into a forced re-login for
everyone.


### 2.7 Failover between IdPs (`issuers`)

A realm can be served by two IdPs: the second has the realm imported from
the first, with the same keys. Every `C_AUTHZ` accepts the tokens of both
(one `Authz.jwks` entry per issuer). The BFF then names both IdPs, in order
of preference:

```json
"kw": {
    "issuers": [
        "https://auth.artgins.com/realms/artgins/",
        "https://auth.artgins.es/realms/artgins/"
    ],
    "client_id": "app.example.com"
}
```

The two IdPs do not share sessions. A refresh token presented to the IdP
that did not issue it is refused (`invalid_grant`, "Invalid token issuer",
as verified against the two artgins IdPs on 2026-11-17). So the IdP of a
request depends on the request:

| Request | IdP | When that IdP fails |
|---------|-----|---------------------|
| `/auth/login` | The first IdP that is up | The login goes to the next IdP if this one does not connect within `idp_failover_connect_ms`, fails its discovery, or answers `502`/`503`/`504` before Keycloak takes the login. It also goes there if this one does not answer within `idp_failover_response_ms` and the next IdP is up: an IdP that dies with the keep-alive connection open is only silent. Any other login that reached Keycloak is never sent again. |
| `/auth/refresh`, `/auth/logout` | The `iss` of the refresh token (a JWT, read and not verified, only to choose) | The request fails as with one IdP: the session cannot move. |
| `/auth/callback` | The first IdP | As with one IdP. |

An IdP that failed a login is **down**:
- The logins skip it for `idp_down_retry_ms`. The first login after that
  time tries it again, so there is no timer.
- It is up again when its connection opens (if it was not able to connect), or
  when it answers anything except a 5xx. One that did not answer a login
  stays down until it answers or `idp_down_retry_ms` passes.
- A login waits only `idp_failover_response_ms` for an answer while another
  IdP is up. When the others are down it waits `idp_timeout_ms`: every login
  goes to this IdP, and that is when it is slow. Refreshes and logouts always
  wait `idp_timeout_ms`.

The BFF logs a WARNING when an IdP goes down and an INFO when it is up
again. `view-status` shows each IdP and its state, and the `idp_failovers`
stat counts the logins that went to the next IdP.

The SPA keeps a session whose IdP is down while its access token lives.
After that, at the third `auth_service_unavailable` or `auth_timeout` of
its refresh, it ends the session with that code. The login form then
opens a new session at the IdP that answers. Test:
`tests/c/c_auth_bff/test32_idp_failover`.

### 2.8 Per-host runtime configuration

`yunos/c/auth_bff/batches/<host>/auth_bff.<port>.json`. The shape is
illustrated by the localhost dev example (`batches/localhost/auth_bff.1801.json:55-58`):

```json
"issuer":        "https://auth.artgins.com/realms/artgins/",
"client_id":     "treedb.yunetas.com",
"client_secret": "",
"cookie_domain": ""
```

In a production deployment, those four values are those of the client of the
project's Keycloak realm. See §7 for the project conventions.

**What a browser can make the BFF hold.** The browser side is open to
anybody, before any login, and the batch gives it a pool of channels
(`"__range__": 25`): with every channel taken, the next connection is closed
at once and nobody logs in, refreshes or logs out. So the BFF bounds each
connection. At its start `C_AUTH_BFF` writes three limits into the
`C_PROT_HTTP_SR` below it, whatever the `kw` of that gobj says (the batches
leave it empty), so a batch needs nothing to have them:

| Attribute of `C_AUTH_BFF` | Default | Effect |
|---|---|---|
| `browser_max_body_size` | `16384` bytes | A longer body is answered `413 Content Too Large`, with ONE warning (*"HTTP body larger than its limit, message refused"*), and never reaches the BFF. |
| `browser_timeout_request` | `10000` ms | A request that began and is not whole in this time is answered `408 Request Timeout`, with ONE warning (*"HTTP request not received in its time, request refused"*). A connection that sends no request is dropped in silence. The first request counts from the open of the connection. |
| `browser_timeout_inactivity` | `75` s | A connection with nothing received is closed: between requests, and while it waits for an answer. Keep it over `idp_connect_timeout_ms` plus `idp_timeout_ms`. |

To change one, set it in the `kw` of `C_AUTH_BFF` in the batch (and bump the
`__version__` of the batch):

```json
"gclass": "C_AUTH_BFF",
"kw": {
    "issuer": "https://auth.example.com/realms/myrealm/",
    "client_id": "treedb.yunetas.com",
    "browser_max_body_size": 16384,
    "browser_timeout_request": 10000,
    "browser_timeout_inactivity": 75
}
```

Up to 7.33.0 none of them existed. A body was held up to half the largest
memory block of the yuno (100 MB in `auth_bff`) and parsed when json, before
any check of the BFF: three connections that sent 90 MB each held 280 MB, and
one json of 20 MB took 1.1 GB while it was parsed. And a connection was kept
for as long as one byte came every 300 s (`timeout_inactivity` of
`C_PROT_HTTP_SR`, which every read puts back), so 25 idle connections left
everybody without login.

The limits bound what ONE connection holds and for how long. They do not make
the pool larger: a peer that opens connections as fast as the BFF drops them
still takes the channels. Size `__range__` for the browsers the BFF serves (a
browser keeps up to six connections to a host), and limit the connections per
address in front of a BFF open to the Internet. Test:
`tests/c/c_auth_bff_browser_limits`.

**The brake of `/auth/login`, and the address of the browser.** A login is
a password grant at the IdP, and the BFF sends it from its own address: the
IdP sees every login of every browser as one client. Keycloak counts
failed logins per user, not per address (its brute force detection locks the
account, and is off by default), so what tells clients apart is a limit per
address in front of it (a proxy, a WAF, Fail2Ban on its events), and that
limit sees the BFF only: one attacker makes it refuse everybody. And the BFF
itself took as many logins as came. Both answers are opt-in:

| Attribute of `C_AUTH_BFF` | Default | Effect |
|---|---|---|
| `max_login_failures` | `0` (no brake) | Over 0: the logins of one user from one address that did not pass are counted. So many go to the IdP with no wait. From the one that reaches it, the next login of that pair goes only after a wait. Until then it gets `429 auth_rate_limited` with a `Retry-After`, and the IdP is not asked. |
| `login_failure_wait` | `1000` ms | The first wait. Each login after it waits twice the one before. |
| `login_failure_max_wait` | `60000` ms | The longest wait. A pair is forgotten when the IdP accepts one of its logins, or 10 times this after its last one. |
| `max_login_failure_records` | `10000` | Pairs kept in memory, for all the channels of the yuno. A full table forgets the oldest (a WARNING, at most one per minute). |
| `idp_forward_client_address` | `false` | The requests to the IdP carry `X-Forwarded-For: <address of the browser>`. |
| `client_address_header` | empty | Behind a proxy: the header in which the proxy writes the address of the browser. Empty: the address is the peer's of the connection. |
| `trusted_proxies` | `["127.0.0.1", "::1"]` | The peers whose `client_address_header` is read. |

```json
"gclass": "C_AUTH_BFF",
"kw": {
    "issuer": "https://auth.example.com/realms/myrealm/",
    "client_id": "treedb.yunetas.com",
    "max_login_failures": 5,
    "idp_forward_client_address": true
}
```

With these values the sixth login of `alice` from `198.51.100.7` within a
second of the fifth gets:

```
HTTP/1.1 429 Too Many Requests
Retry-After: 1

{"success": false, "error_code": "auth_rate_limited", "error": "Too many login attempts, please try again later"}
```

How it counts:

- A login is counted when the BFF takes it, not when the IdP answers, so the
  logins in flight on other channels count too. A login that the IdP accepts
  forgets its pair. A login that the IdP did not judge comes off the count,
  and the wait that it started ends: the queue of the channel is full
  (`503`), the IdP is down, closes the connection or answers `5xx`
  (`502 auth_service_unavailable`), or it does not answer in time (`504`).
  Up to 7.34.57 those logins stayed counted, and after an outage of the IdP
  the right password got `429`. A login whose browser is gone stays counted
  until the next accepted one.
- By user AND address, so the logins of an attacker do not keep out the user
  who logs in from another address. The username is compared in lower case
  (an IdP takes `Alice` and `alice` for one user). An ipv6 is its /64.
- The first refused login of each wait logs a WARNING (*"👤BFF login refused
  and not sent to the IdP ..."*), the others are counted in the next log of
  the pair. The `logins_braked` stat of each channel counts them.
- It does not stop a spray of one password over many users, nor an attacker
  with many addresses: the lockout of the IdP and a limit of connections per
  address in front of the BFF are still needed.

**Behind a proxy on the same host** every browser has the address of the
proxy, `127.0.0.1`: with `max_login_failures` alone, five wrong logins of
`alice` by anybody keep `alice` out (for `login_failure_max_wait` at most
after the last one), and `X-Forwarded-For` says `127.0.0.1`. Tell the
BFF which header the proxy writes:

```nginx
location /auth/ {
    proxy_pass http://127.0.0.1:1801;
    proxy_set_header Host $http_host;
    proxy_set_header X-Real-IP $remote_addr;
}
```

```json
"client_address_header": "X-Real-IP",
"trusted_proxies": ["127.0.0.1", "::1"]
```

The header is read only on a connection whose peer is one of
`trusted_proxies`: a browser that reaches the BFF directly cannot give itself
an address. And the proxy must WRITE it: nginx passes on the headers of the
browser it does not set, so a `client_address_header` the proxy does not set
is whatever the browser sent. `proxy_set_header X-Real-IP $remote_addr`
replaces it. With `X-Forwarded-For $proxy_add_x_forwarded_for` nginx adds
the address at the end of what the browser sent, and the BFF takes the LAST
address of the header. A trusted proxy whose header is missing or is no
address logs a WARNING (*"👤BFF a trusted proxy did not write the address of
the browser in client_address_header ..."*, at most one per minute) and the
address is the proxy's.

**What the IdP needs to believe `X-Forwarded-For`.** The BFF sends ONE
address, the one it found, and nothing a browser sent. Keycloak reads it only
with `--proxy-headers xforwarded`, and then from anybody unless
`--proxy-trusted-addresses` names the BFF (and its own proxy): set both, or
whoever reaches Keycloak directly writes its own address into the events.
When a proxy stands in front of Keycloak it must pass the header of the BFF
on, and only of the BFF (nginx: `set_real_ip_from <address of the BFF>;
real_ip_header X-Forwarded-For;` and `proxy_set_header X-Forwarded-For
$remote_addr;`). A proxy that replaces `X-Forwarded-For` with its own peer
shows the BFF again. Test: `tests/c/c_auth_bff/test37_login_brake`.

### 2.9 Diagnose a failure of the IdP

The browser never sees the cause: the BFF maps every IdP failure to a stable
code of its own catalog (`c_auth_bff.h`). The log carries the cause.

When the mapping is one of the three generic ones —
`auth_unexpected_error`, `auth_config_error`, `auth_service_unavailable` —
`send_token_to_browser` writes the answer of the IdP:

```
"msg": "👤BFF IdP rejected the request", "action": "login", "idp_status": 401,
"idp_error": "invalid_client",
"idp_description": "Invalid client or Invalid client credentials",
"client_id": "app.example.com", "browser_code": "auth_config_error"
```

Read `idp_error` and `client_id` first. The example above is a client that no
longer exists in the realm, which is the failure that a deleted or renamed
client gives.

The four specific mappings (`invalid_credentials`, `session_expired`,
`account_disabled`, `auth_rate_limited`) name the cause by themselves, so they
travel on the single line of `send_error_response` and add nothing more. A
wrong password is not a diagnosis problem.

### 2.10 Pending bugs

Two issues are known and not fixed:

- **HTTP_CL chain leak** ([`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)). Under rapid
  browser-disconnect during a `/token` call, the outbound
  [`C_PROT_HTTP_CL`](#gclass-c-prot-http-cl) chain to Keycloak is not always released cleanly.
- **No real-IdP smoke tests.** The auth_bff test suite at
  `tests/c/c_auth_bff/` runs against [`c_mock_keycloak.c`](https://github.com/artgins/yunetas/blob/7.48.0/tests/c/c_auth_bff/c_mock_keycloak.c) only. Live
  Keycloak regressions are caught manually.

---

## 3. JWT validation on incoming requests

### 3.1 The Cookie crossing the WS upgrade

The browser's WebSocket upgrade request includes the cookies set by the
BFF (same host, and a cookie is not scoped by port).
[`C_WEBSOCKET`](#gclass-c-websocket) parses the headers of the upgrade and
passes the `Cookie` header to [`C_IEVENT_SRV`](#gclass-c-ievent-srv) as
`http_cookie` in the kw of `EV_ON_OPEN`, with the `Origin` and the `Host` of
the upgrade (`http_origin`, `http_host`).

**The cookie is taken only from an allowed `Origin`.** A browser sends the
cookie whatever page opens the websocket, an upgrade has no CORS preflight,
and `SameSite=Strict` says same SITE: a page of a sibling subdomain sends it
too. So a card with no `jwt` gets its token from the cookie only when the
`Origin` of the upgrade is allowed:

- **With a list of origins**, the `Origin` must be exactly one of it (scheme,
  host and port), as the BFF's `allowed_origin` (§2.2). The list is
  `allowed_origins` of the gate (`C_IEVENT_SRV`, in the `kw` of its tree),
  or, when the gate has none, `allowed_origins` of the yuno. A gate is not a
  service, so no `global` key reaches it, and its tree is often compiled
  into the yuno: the yuno's list is the one a batch sets.
- **With no list** (the default), the gate serves its own host only. The
  `Origin` must be `https://` and the host name of the `Host` header of the
  upgrade, or `http://` and it on a connection that is not TLS. This is
  WIDER than the BFF's rule, which compares the whole `Host`: the port is
  not compared, because the SPA (443) and its gate (another port) are one
  host name and a cookie is not scoped by port (§8.12). So a page served
  from another port of the gate's host name can use the cookie. A list
  closes that.

Any other `Origin`, none, `null` (also when it is in the list), or two
`Origin` lines: the card is refused with a negative `EV_IDENTITY_CARD_ACK`
(*"Origin not allowed to use the session cookie"*), `C_AUTHZ` is not asked
(it records nothing of the attempt), and the gate logs one WARNING per card:

```
"msgset": "Auth",
"msg": "Identity card refused: the Origin of the upgrade is not allowed to use the session cookie",
"origin": "https://evil.example.com", "host": "app.example.com:1800",
"allowed_origins": "[]", "peername": "203.0.113.7:51234"
```

A card that carries its `jwt` is not checked, whatever its `Origin`: its
sender held the token (a yuno, `ycommand`, an SPA that got it from
`/auth/token`). A `C_WEBSOCKET` client sends its own address as `Origin`
and no cookie.

The SPA of the batches is served from the host name of its gate
(`https://app.example.com`, `wss://app.example.com:1800`) and needs nothing.
Three layouts are refused until the yuno of the gate names the origin of its
SPA:

- an SPA on another host name (`cookie_domain`),
- a proxy in front of the gate that does not pass the `Host` on (or nginx:
  `proxy_set_header Host $http_host;`),
- the dev server (`http://localhost:5173`) with a `wss://localhost:<port>`
  gate, an `http://` Origin on a TLS connection.

In the batch of the yuno:

```json
"yuno": {
    "allowed_origins": ["https://app.example.com"]
}
```

or for one gate, in the `kw` of its `C_IEVENT_SRV`:

```json
{
    "name": "input-(^^__range__^^)",
    "gclass": "C_IEVENT_SRV",
    "kw": {
        "allowed_origins": ["https://app.example.com"]
    }
}
```

### 3.2 Reading the JWT

[`c_ievent_srv.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_ievent_srv.c) declares two volatile attributes the channel
exposes after auth:

- `http_cookie` — the raw cookie header. `C_WEBSOCKET` captures it during
  the upgrade, and `C_IEVENT_SRV` writes it from the kw of `EV_ON_OPEN`.
- `jwt_payload` — the decoded JWT payload, set by `c_authz` once the token
  is verified.

The comment at [`c_ievent_srv.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_ievent_srv.c) is explicit: *"HACK set by c_authz,
this gclass is an external entry gate!"* — it is about `jwt_payload`. The
path is split in two: `C_IEVENT_SRV` takes the `access_token` out of
`http_cookie` and puts it in the identity card (unless the card already
carries a `jwt`), and **`C_AUTHZ` verifies it** and writes `jwt_payload`.

### 3.3 Signature verification: libjwt

`kernel/c/libjwt/` — Yuneta vendors a copy of libjwt. The verification
entry point is [`jwt_parse()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/libjwt/src/jwt-verify.c#L136) in [`jwt-verify.c:136`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/libjwt/src/jwt-verify.c#L136). The [JWKS] endpoint gives the keys(https://datatracker.ietf.org/doc/html/rfc7517)
fetched from the issuer (cached, refreshed on rotation). The crypto
backend is OpenSSL or mbedTLS, runtime-selectable via the same `ytls`
abstraction used by TCP.

### 3.4 Claim validation: the `azp` → `client_id` migration

`C_AUTHZ` validates these claims of a login token: `iss` (the issuer of one
of its `jwks`), `exp` (expiry), and `nbf` if present. The token must also
have an `email` that is verified.

A token with no `exp` does not expire for `C_AUTHZ`. The identity providers put it in each
login token. If one of yours does not, set `max_token_age` (below): it needs `iat`, and refuses the old tokens.

**The client of the token (`accepted_clients`, new in 7.45.0).** The `azp`
(authorized party) of a token is the client that asked for it: the
`client_id` of a BFF, or the one of a CLI tool. All the clients of a realm
have the same `iss`. Without a list, the token that a user gave to one
application of the realm also opens a session in the yunos of the others,
with the roles that the user has there. With `accepted_clients`, a yuno takes
only the tokens of the clients in its list:

```json
"global": {
    "Authz.accepted_clients": ["app.example.com", "cli.example.com"]
}
```

Put in the list each client that logs in to that yuno: the SPA, and the
client of the CLI tools. If you forget one, its users cannot log in. By
default the list is empty, and any client of the issuer is taken. A text is
a list of one client. A value of another type refuses every login token, and
an ERROR says it at the start. Details in
the [`C_AUTHZ` reference](#gclass-c-authz).

In the versions of the BFF before 2026-04-30, the attribute `client_id` had
the name `azp`. New configurations must use `client_id`.

**The age of the token (`max_token_age`, 7.30.14+).** `exp` is what the
identity provider decides, and a Keycloak access token can live 20 days.
`C_AUTHZ`'s `max_token_age` (seconds, `0` = no limit) is Yuneta's own limit:
a login token opens a session only if its `iat` is no more than that many
seconds old. A session already open is not cut. The users of
`token_age_exempt_users` are not checked (a token that cannot be renewed).
Details and an example in the
[`C_AUTHZ` reference](#gclass-c-authz).

**CLI grant type — ROPC, Keycloak-only (PKCE deferred by design).** The CLI
tools authenticate via `c_task_authenticate`, which POSTs
`grant_type=password` (ROPC: username + password + `client_id`). This works
against Keycloak (every deployed IdP) but Auth0 / Cognito / Azure AD /
Authentik disable ROPC by default. Replacing it is **not** a drop-in to PKCE:
all six callers (`ycli`, `ycommand`, `ystats`, `ytests`, `ybatch`, `mqtt_tui`)
are headless or TTY with no browser, so the interactive authorization-code +
loopback flow does not apply. The real path — **device-flow** (RFC 8628) for
interactive use plus **client-credentials** for headless CI — is deferred until
a non-Keycloak IdP is adopted. Until then, do not point a CLI at a
ROPC-disabled IdP. Full analysis in `TODO.md`.

### 3.5 The `__username__` attribute

After successful authn, [`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c) writes the resolved
username into the source gobj's `__username__` attribute:

```c
gobj_write_str_attr(src, "__username__", username);
```

Every later authz check pulls `__username__` from there. Code calling
into the framework on behalf of a user can populate this attribute
manually for test fixtures. In production a JWT always gives this value.

---

## 4. Authorization: `C_AUTHZ`

The `C_AUTHZ` gclass ([`kernel/c/root-linux/src/c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c), 4114 lines)
is the singleton authorization service. One instance per yuno (created
as the default `authz` service in the `yuno_citizen` template, see
[`SCAFFOLDING.md`](SCAFFOLDING.md) §5.1). Other gobjs find it with
`gobj_find_service_by_gclass(C_AUTHZ, TRUE)` ([`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c)).

### 4.1 The `authzs` treedb schema

[`kernel/c/root-linux/src/treedb_schema_authzs.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/treedb_schema_authzs.c). Three topics:

| Topic           | pkey        | Notable columns                                                       |
|-----------------|-------------|-----------------------------------------------------------------------|
| `users`         | `id`        | `disabled`, `max_sessions`, `credentials`, `properties`, `__sessions`, `roles[]` (fkey to roles) |
| `roles`         | `id`        | `parent_role_id` (fkey for inheritance), `service`, `permission`, `permissions[]`, `deny`, `parameters`, `users{}` (dict hook back to users) |
| `users_accesses`| `id`+`tm`   | login audit: `ev`, `ip`, `jwt_payload`                                |

`__sessions` is not persistent: it holds the live sessions of the user, **one
entry per connection**, keyed by an id made at the login (a uuid). Each entry
names its channel (`channel_gobj`) and, for a login with a token, the session
of the IdP (`sid`: the `sid` of the token, or its `session_state`, or `""`
when it has neither):

```json
"__sessions": {
    "48d81f30-ead2-4368-9834-cef82bf60bc0": {
        "id": "48d81f30-ead2-4368-9834-cef82bf60bc0",
        "channel_gobj": 343148672,
        "sid": "aa4fb7ce-2c11-4e7f-8f4e-0d1c6f3b9a55"
    }
}
```

It is what `disable-user`, `delete-user` and `EV_REJECT_USER` walk, so they
drop every connection of the user. Up to 7.33.0 the `sid` was the key: two
tabs, a reconnection or a copied token shared one entry, the close of any of
them removed it, and the others stayed in session out of reach of all three.

`max_sessions` counts sessions of the IdP, not connections, as up to 7.33.0:
the connections of one token are one session (the tabs of a browser, the
agents that share a token), the logins with a token that has no `sid` are
one session, and a login by password is a session of its own. A new login
does not count its own session of the IdP. When the user holds
`max_sessions` other sessions, the oldest one goes, with every connection it
holds (one WARNING, *"Drop session, max sessions reached"*, for each). With
`max_sessions` 2, three tabs of one token stay, and a third token drops the
connections of the first one.

The oldest session is often the link that a yuno keeps open. When other
programs log in with the account of that yuno, its link is the first one to
go. The yuno connects again, and it has no link in the meantime. Give each
program its own account, or give more sessions to the account of the yuno:

```bash
# The default of the control center and of the agents is 4 for each user
ycommand -c 'command-yuno id=<yuno> service=authz command=set-max-sessions username=deployer@example.com max_sessions=16'
```

Roles can inherit from a parent (`parent_role_id`) — [`get_user_roles()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c#L5304)
at [`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c) walks the chain and accumulates effective
authzs.

A permission check weighs only the roles of the service it asks for. The
`required_services` of the identity card is read at login, by
`get_user_roles()`, to say which services the channel can reach (the keys of
`services_roles`). It never adds the permissions of one service to another.
Up to 7.29.1 the check read `required_services` from the kw of the command
too -- a kw the client writes -- so `update-node ...` sent to `treedb_A` with
`"required_services": ["treedb_B"]` in its kw was granted by a child role
that gives `update` (or `*`) in `treedb_B`. Pinned by
`tests/c/authz_scoped_permissions` (case 8).

(authz-scoped-permissions)=
#### Scoped permissions: `parameters` (7.27.15+)

A role grants its `permission`, and each entry of its `permissions` list
(`{permission, deny}`), for **every** use of that permission. Its
`parameters` narrow that: a dict of kw keys, each with the value, or the list
of values, the kw of the check must carry. A grant whose scope does not match
the kw is left out, as if the role did not have it. An entry of `permissions`
can carry its own `parameters`, which replace the role's for that entry. A
role with no `parameters` grants as before. The examples below are of a
service `scenarios` that keeps scenarios by id (`tests/c/authz_scoped_permissions`
plays one. The control center was one up to 7.34.37).

```json
{
    "id": "load-test-viewer",
    "realm_id": "*",
    "service": "scenarios",
    "permission": "read-scenarios",
    "parameters": {"scenario_id": ["load-test"]},
    "permissions": [
        {"permission": "run-scenarios"},
        {"permission": "write-scenarios", "parameters": {"scenario_id": "load-test-draft"}}
    ]
}
```

That role reads and runs `load-test` and writes `load-test-draft`,
and a check of `read-scenarios` with no `scenario_id` in its kw is refused:
the scope cannot match a key that is not there. The values are compared as
json -- `"1"` does not match `1`, nor `"S1"` `"s1"` -- and a key is read from
the kw as a key, never as a path. Both sides fail CLOSED: a grant needs every
key of its scope in the kw, and a scoped `deny` applies unless the kw carries
a key of its scope with a value out of it. So `{"permission":
"run-scenarios", "deny": true, "parameters": {"scenario_id": ["s1"]}}` after a
plain `run-scenarios` lets the role run everything but `s1`, and a check that
names no `scenario_id` is denied. A `parameters` that is not a dict grants
nothing, denies everything, and logs an ERROR (*"parameters of a role is not
a dict: its grant is left out"* / *"... its deny applies to all"*). It is the
same for a key whose value can be equal to none (7.45.0+): a null, a
dict, an empty list, or a value that is not of the type that the permission
declares for the key. For `scenario_id`, a string, `{"scenario_id": null}`,
`{"scenario_id": []}` and `{"scenario_id": 1}` are three of them, also beside
other keys, in any order, and
`{"scenario_id": ["1"]}` is right. A check that says the key with another type
is the same as a check that does not say it. For a key that is a real, 2 and
2.0 are one value. `deny` of an entry is optional (false). Up to 7.27.13, an entry without it logged *"path NOT
FOUND"* on every check. `deny` must be a boolean. An entry with another value, for example `"deny": 1` or
`"deny": "true"`, denies, and it logs the ERROR *"`deny` of a permission of a role is not a boolean: the entry denies"*
(7.45.0+). Up to 7.44.5 such an entry was a grant.

The scope is what the service asks with, so a service has to SAY which keys
it builds: a scope can name only the keys the permission declares, the
`items` of its `SDATAAUTHZ` (listed as its `parameters` by `authzs`). A key
that the permission does not declare can be in the client's own kw (a
client that puts the scoped key beside a request for something else can
answer the check for it), so a scope on it grants nothing, denies all, and
logs an ERROR (*"a role scopes a permission on a key it does not declare"*).
A declared key must also be a VALUE (a string, a number, a boolean): the one
json key declared, the `kw` of the global authzs (`__execute_command__`,
`__inject_event__`, `__subscribe_event__`, `__read_stats__`,
`__reset_stats__`), is the request as the client sends it -- for a command,
read before its parameters, so not what the command executes. A scope on it
also grants nothing, denies all, and logs an ERROR (*"a role scopes a
permission on a key that is not a value"*). Up to 7.29.1 it was compared whole:
a grant held only when the client sent exactly that kw, and a deny never
applied to any other one. Scope `__execute_command__` on `command`, which the
parser builds from the command it found:

```json
{"permission": "__execute_command__", "parameters": {"command": ["list-yunos", "stats"]}}
```
Declaring a key is a promise: the service checks that permission with a kw it
BUILDS from the thing it acts on, never with the client's. The service
`scenarios` declares `scenario_id` for its three permissions and asks them
with `{scenario_id, __username__}` only:

```c
PRIVATE sdata_desc_t pm_authz_scenario[] = {
SDATAPM (DTP_STRING,    "scenario_id",  0,              0,          "The scenario the permission is asked for"),
SDATA_END()
};
PRIVATE sdata_desc_t authz_table[] = {
SDATAAUTHZ (DTP_SCHEMA, "read-scenarios",   0,      0,      pm_authz_scenario, "Permission to read the scenarios and their runs"),
...
};
```

A service that checks with a kw that does not carry the key refuses every
scoped grant. Pinned by `tests/c/authz_scoped_permissions`.

[`gobj_user_has_authz_on()`](#gobj_user_has_authz_on) makes that kw (after
7.44.5). The service gives the scope, and the function takes from the request
only who asks. Use it for each permission that declares keys:

```c
if(!gobj_user_has_authz_on(
    gobj,
    "read-scenarios",
    json_pack("{s:s}", "scenario_id", scenario_id), // what is going to be read
    kw,     // not owned: only who asks is taken from it
    src
)) {
    // refuse with -403
}
```

The runtime services build these keys (7.45.0+):

| Service | Permission | Keys of the scope |
|---|---|---|
| `C_NODE` (a treedb) | `create` | `treedb_name`, `topic_name` |
| `C_NODE` (a treedb) | `read`, `update`, `delete` | `treedb_name`, `topic_name`, `id` |
| `C_TRANGER` | all | `topic_name` |
| `C_TREEDB` | `create-delete`, `write`, `read` | `treedb_name` |
| `C_AUTHZ` (its users) | `create`, `read`, `update`, `delete` | those of the treedb of the users: `users` and the `username`, `roles` and the role |

Seven rules follow from this:

- A command that acts on a whole topic (a list, a snap) has no `id` to give,
  so a permission scoped to some ids does not let it run.
- A link changes its two ends. `link-nodes`, `unlink-nodes`, the links inside
  an `update-node` with `autolink`, and the `role` of `create-user` and
  `update-user` ask `update` on the parent and on the child.
- A child with an fkey of one value has only one parent. A `link-nodes` that
  gives it another one takes it away from the first, so it asks `update` on
  the first too.
- A `delete-node` with `force` unlinks the children of the node. It asks only
  `delete`, on the node: who can delete a node can leave its children without
  that parent.
- A `role` replaces the roles that the user has. So it also asks `update` on
  each role that the user loses. `register-idp-user` with a `role` does the
  same for an email that has a record here.
- `children` and `jtree` show nodes of other topics, so they ask `read` on
  each topic that they show.
- A `C_TRANGER` command that names an open list or an iterator is asked on the
  topic of that list.

Two services find a treedb by its name, and the scope is asked with the name
that they use:

- `C_TREEDB` finds an open treedb in any case of letters. So a `deny` on
  `treedb_x` is also a deny for a request that says `TREEDB_X`.
- `topics` and `treedb-info` of a `C_NODE` can name another treedb of the same
  tranger. Then the permission `read` is asked in the service of that treedb,
  and with no such service the answer is -403.

Pinned by `tests/c/authz_scoped_commands`. This role edits one department and
reads all of them, and it cannot give a user a role:

```json
{
    "id": "edit-sales",
    "realm_id": "*",
    "service": "treedb_company",
    "permission": "update",
    "parameters": {"topic_name": "departments", "id": "sales"},
    "permissions": [
        {"permission": "read", "parameters": {"topic_name": "departments"}}
    ]
}
```

:::{warning}
Give `update` on the topic `users` of a users treedb only to a user who can be
trusted as `root`. It lets its holder set the password of any user, `root`
users included, and log in as that user. Scope it to an `id` when one user is
enough.
:::

**A deny against a grant: the order decides, unless `deny_wins`.** The
grants and the denies of all the roles of a user go into one table in the
order the roles are read: for one permission the last entry weighed stays,
and between `*` and the permission asked the first one weighed answers. So
the deny above holds because it comes AFTER the plain `run-scenarios` of its
role. A grant after it (or in a role read later) lifts it, and a role
`"permission": "*"` with an entry `{"permission": "delete", "deny": true}`
still grants `delete`. A check allowed over a deny logs a WARNING (*"A deny
of the user's roles is not applied"*, at most one a minute). With
`"Authz.deny_wins": true` (off by default, new after 7.33.0) a deny in whose
scope the check falls, of the permission asked or of `*`, refuses it
wherever it is:

```json
"global": {
    "Authz.deny_wins": true
}
```

Pinned by `tests/c/authz_scoped_permissions` (case 10, both ways).

### 4.2 The `yuneta` super-user

[`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c):

```c
if(strcmp(username, "yuneta") != 0) {
    gobj_log_warning(…, "Without JWT/passw only yuneta is allowed", …);
    return json_pack(…, "comment", "Without JWT/passw only yuneta is allowed", …);
}
```

`yuneta` is the only user permitted to authenticate **without** a JWT
or password. This is the authentication-side bypass — there is **no
matching authz bypass**. The agent's `__username__` attribute defaulting
to `"yuneta"` ([`c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c)) gives the agent itself this bypass for
its local CLI calls.

If a check is enforced (see §4.5), `yuneta` does *not* automatically
pass. The authz check is a separate lookup. In production deployments
`yuneta` usually owns every role. The one exception is a `C_AUTHZ` with no
users treedb (*local access only*, §4.8): there nobody's roles can be asked,
and `yuneta` has every permission (7.30.21+).

(yuno-auth-login-by-address)=
**The login without a token is a login by ADDRESS.** `C_AUTHZ` lets in a
peer that sends no token and no password when its address says so:

| The peer | Logged in as | Roles |
|---|---|---|
| `127.0.0.*` (the local host), user `yuneta` | `yuneta` (*"User yuneta authenticated by local ip"*) | its real roles: `root` in the seed of every yuno, so a superuser that reaches every service, `__yuno__` included |
| an address of the yuno's `allowed_ips` (`add-allowed-ip`), user `yuneta` | `yuneta` (*"User authenticated by Ip allowed"*) | its roles in the users store |
| any other address | refused, *"Without JWT/passw only localhost is allowed"* | -- |

This is how `ycommand` reaches the agent of its own node:

```bash
ycommand -c 'list-yunos'      # ws://127.0.0.1:1991, no token: yuneta, root
```

The address is the one of the transport. An identity card that carries a
`peername` or a `sockname` of its own is read without them.

**The trap: a proxy on the same host.** nginx on the host of a yuno, in front
of its `C_IEVENT_SRV`, connects from `127.0.0.1`, so every browser behind it
is a local peer. A client that sends an identity card with an empty `jwt`, no
cookie and the user `yuneta` is `yuneta`, root, with no login at all. Nothing
else helps: a denied address cuts the users with a token too (they also connect
from `127.0.0.1`), and the seed `yuneta` cannot be deleted. A yuno behind a
proxy turns the login by address off with `trust_peer_ip` (7.30.15+,
`SDF_RD`, default `true`):

```json
"global": {
    "Authz.trust_peer_ip": false
}
```

Then a peer with no token and no password is refused, from any address, with
a WARNING *"Without JWT/passw the peer address is not trusted"*. The BFF
cookie, the `jwt` of the card and a password log in as before. The setting is
per yuno (all its logins go through its one `C_AUTHZ`), so a yuno behind a
proxy whose local clients log in without a token gives them one first. The
agents keep the default. On an older SDK the stopgap is to make the proxy
connect from an address out of `127.0.0.*`, in every `location` it proxies:

```nginx
location /ws {
    proxy_bind 127.0.1.1;
    proxy_pass https://127.0.0.1:1840/;
    proxy_http_version 1.1;
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection "upgrade";
    proxy_set_header Host $http_host;
}
```

It is fragile: the next `location` added without it opens the trap again.
The page of [`C_AUTHZ`](../../../docs/doc.yuneta.io/api/gclass/auth.md) and the
[BFF guide](../../../docs/doc.yuneta.io/guide/guide_oauth2_pkce_bff.md) say the
same, and `tests/c/authz_login` pins it.

**`allow_anonymous_in_localhost` true widens it to ANY user.** That attr
(`SDF_RD`, default `false`) drops the *"only yuneta"* check: a local peer, or
one of `allowed_ips`, then logs in as whatever username it writes in its
card, with no password -- from `127.0.0.*` with the roles of that user, which
can be an administrator's email:

```json
{"username": "admin@example.com", "jwt": "", "__md_iev__": {...}}
```

is `admin@example.com`, with no password, from any local process (or from
every browser behind a local proxy). Leave it `false`. `trust_peer_ip` false
closes this too.

**A page of a browser is not a local program.** A page of any web can open a
websocket to `127.0.0.1` of the machine that shows it. `C_IEVENT_SRV` reads the
`Origin` of the upgrade, and `C_AUTHZ` refuses a card with no token and no
password when the page is from another host. Up to 7.34.57 that page was
`yuneta`, root. To let a page of another host log in by its address, name it in
`allowed_origins` of the yuno. The table of cases is in
[`C_AUTHZ`](../../../docs/doc.yuneta.io/api/gclass/auth.md#authz-foreign-page).

**The seed cannot be deleted.** `Authz.initial_load` holds the seed `root`
role and the `yuneta` user ([`c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c) `main.c`). `C_AUTHZ` hands the
attr down to its treedb's `C_NODE` at `mt_create`, and `C_NODE` applies it on
every master start: it creates any missing seed record, writes a declared
link that is missing, and marks the record **immutable** with
`treedb_set_node_immutable()`. CRUD operations can therefore never remove the
powers of the local trusted user. `delete-node` refuses an immutable record,
and **`force` does not override it**. The link `yuneta` → `roles^root^users`
is protected too: `C_NODE` refuses to unlink a link a seed declares, to
update the seed dropping it, or to delete the role it hangs from
([`YUNO_TREEDB.md`](YUNO_TREEDB.md) §3.10). Deployed stores become protected on
their next restart, with no schema change and no wipe, because the mark is
md2 metadata and not a column (see [`YUNO_TREEDB.md`](YUNO_TREEDB.md) §3.10).
Only the two seed **records** are frozen. The `roles` and `users` **topics**
stay ordinary: they are editable, and other roles and users delete normally.
agent22 shares the store as non-master and does not run the loop.

The loop used to live in `C_AUTHZ` `mt_start`, written for one treedb. It is
`C_NODE`'s now, so **any** treedb gets it by declaring `initial_load` — the
authz seed is one caller of a general facility, and `Authz.initial_load` keeps
its name and its shape.

### 4.3 [`gobj_user_has_authz`](#gobj_user_has_authz)

The predicate. [`gobj.h`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.h), body at [`gobj.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.c):

```c
PUBLIC BOOL gobj_user_has_authz(hgobj gobj, const char *authz, json_t *kw, hgobj src);
```

Resolution order:

1. The gclass's own `mt_authz_checker` method, if declared
   ([`gobj.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.c)).
2. The globally-installed `__global_authorization_checker_fn__`
   ([`gobj.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.c)). This is set by `C_AUTHZ` at registration.
3. If neither is installed, **returns `TRUE`** (default-allow).

That last point matters: a yuno with no `C_AUTHZ` service running has no
authz enforcement at all. Every call passes.

### 4.4 The `pm_*` and `SDATAAUTHZ` schemas

[`gobj.h`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.h). Two macros define the schema:

- `SDATAPM(type, name, flag, default, description)` — a parameter row.
- `SDATAAUTHZ(...)` — declares an authz that a command requires (with
  optional alias and items schema).

A command's parameter schema is declared once as a `sdata_desc_t` array
and referenced in the `SDATACM2` row in the command table. Example from
[`c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c):

```c
PRIVATE sdata_desc_t pm_run_yuno[] = {
    SDATAPM(DTP_STRING, "id",        0, 0, "Id of yuno"),
    SDATAPM(DTP_STRING, "realm_id",  0, 0, "Realm Id"),
    SDATAPM(DTP_STRING, "yuno_role", 0, 0, "Yuno Role"),
    …
};
```

The framework treats `pm_run_yuno` as a parameter schema for input
validation (which **is** enforced). The authz-flag handling on commands
is gated behind a yuno attr (next section).

(yuno-auth-command-authz-check)=
### 4.5 The command authz check — re-armed, gated opt-in

The `SDF_AUTHZ_X` check at the command-dispatch boundary in
[`command_parser.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/command_parser.c)
was commented out for years. It is now **re-armed** but **gated** behind a
yuno attr, so the default stays non-breaking:

```c
if(cnf_cmd->flag & SDF_AUTHZ_X) {
    hgobj yuno = gobj_yuno();
    BOOL authz_enabled = yuno &&
        gobj_has_attr(yuno, "enable_command_authz") &&
        gobj_read_bool_attr(yuno, "enable_command_authz");

    if(authz_enabled && src != gobj) {              // self-issued cmds bypass
        json_t *kw_authz = json_pack("{s:s}", "command", command);
        json_object_set(kw_authz, "kw", kw);        // checker owns kw_authz
        if(!gobj_user_has_authz(gobj, "__execute_command__", kw_authz, src)) {
            // logged (MSGSET_AUTH), then:
            return build_command_response(gobj, -403,
                json_sprintf("No permission to execute command: '%s'", command), 0, 0);
        }
    }
}
```

The three pieces that make it safe:

- **The gate — `enable_command_authz`.** A new `SDF_RD` boolean attr on
  `c_yuno` (`enable_command_authz`, default `"0"`,
  [`c_yuno.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_yuno.c)).
  The check runs **only** when this is TRUE. `SDF_RD` (not `SDF_WR`) on purpose:
  the runtime `write-attr` command cannot turn authz *off* at runtime — only
  config or code can set it. Absent attr → off.
- **External-only — the kw `__username__` marker.** The check fires **only for
  external commands**: those whose kw carries `__username__`, the authenticated
  principal that [`c_ievent_srv`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_ievent_srv.c)
  injects (`kw_set_dict_value`, overwrite — a wire client cannot spoof it) on
  every dispatched wire command. **Internal `gobj_command()` calls carry no kw
  `__username__` and are never gated**. Without that rule a yuno denies its own
  startup commands, for example the agent's `open-treedb`, and then it exits.
  (The 2026-06-08 pilot found this.)
- **The self-bypass — `src == gobj`.** This is a second guard. A command that
  a gobj issues to itself is also bypassed, for example the `c_yuno`
  cert-reload walk `gobj_command(child, …, child)`.
- **Deny is logged, not silent** (`MSGSET_AUTH`), and returns `-403` via
  `build_command_response` (gobj-c), not the old root-linux
  `msg_iev_build_response` the commented block referenced.

Effects with the gate **OFF (default):** the same as the old commented state.
Every authenticated caller runs every command. The framework reads the
`SDF_AUTHZ_X` flag, then allows the command immediately.

Effects with the gate **ON:** every `SDF_AUTHZ_X` command requires
`__execute_command__`, resolved through the global `authz_checker` against the
`c_authz` role model. **This needs a running `C_AUTHZ` service** — the default
checker is fail-closed and denies when it cannot find one. If you enable the
gate in a yuno *without* a `C_AUTHZ` role model, it denies all 133
`SDF_AUTHZ_X` commands. Enable it only where a role model exists, and test it
on staging first. It is a breaking change for deployments that assigned no
roles.

> Implemented 2026-06-07 with a gated opt-in posture. **Redesigned 2026-06-08**
> after the agent pilot: the check is now external-only, with the kw
> `__username__` marker, and a global authz resolves on any gobj through the
> `authzs_list` global fallback. The gate therefore no longer denies the
> internal startup commands of a yuno. The fail-open-without-`C_AUTHZ` posture
> and the strict-always-enforce posture are still available. What a node needs
> before you turn the gate on is in `TODO.md` §6. The regression test is
> [`tests/c/command_authz/test_command_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/tests/c/command_authz/test_command_authz.c). It covers six cases:
> gate-off runs, external+deny → -403, internal-command bypass, self-bypass,
> external+granted runs, and global authz resolves.

**The agent of a leaf (7.34.40+).** Every command of the agent carries
`SDF_AUTHZ_X`, and the agent seeds the roles of a closed leaf of a deploy
center (`agent-deploy`, `agent-operate`, `agent-read`, `agent-test`,
`agent-reset-log-counters` since 7.44.4, and `agent-deploy-configs` and
`agent-console` since 7.45.0). A leaf turns the gate on in the json
file of its agent. With the gate off, the flags change nothing. `can-execute`
(7.42.3+) says which commands the gate lets the user run, and executes
nothing. `stats-yuno stats=__reset__` asks a permission of its own,
`reset-yuno-stats` (7.44.4+). `can-execute` answers for that permission and for
the one of `command-yuno` with the parameters `stats` and `inner_commands`
(7.44.5+). See
[A closed leaf](#yuneta-agent-closed-leaf).

### 4.6 `EVF_AUTHZ_SUBSCRIBE` — the subscription check, gated opt-in

[`gobj.h`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.h) declares the flags and [`gobj.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.c) the
matching global authzs (`__inject_event__`, `__subscribe_event__`). Since
7.25.5 the **subscription** check is re-armed, the same way as the command
check of §4.5: it was commented out in `C_IEVENT_SRV` (since v6) and in
`gobj_subscribe_event()`, so a subscription asked nothing. The practical
effect was that the `EV_TREEDB_NODE_*` feed of a treedb went to any
authenticated user, while `C_NODE`'s own commands asked `read` for the same
data.

The check runs in `C_IEVENT_SRV` (`is_subscription_authorized()`), for a
`__subscribing__` message, after the "only PUBLIC events" check. It fires only
when all of these are true:

- **The gate — `enable_subscription_authz`.** An `SDF_RD` boolean attr on
  `c_yuno`, default `"0"`. Like `enable_command_authz`, only config or code can
  set it, and the two gates are independent. Absent or off → every
  subscription is accepted, as up to 7.25.4.
- **The event is flagged `EVF_AUTHZ_SUBSCRIBE`** in the publisher's
  `event_types`. An event without the flag is never checked.
- **The subscription is external.** Only `C_IEVENT_SRV` asks, and every
  subscription that arrives there is from a peer, with the authenticated
  `__username__` that `C_AUTHZ` wrote on the channel. An internal
  `gobj_subscribe_event()` never goes through it and is never checked.

The permission asked is the one of the **publisher's gclass whose alias is
`__subscribe_event__`**, so a subscription asks what a read of the same data
asks. When the gclass names none, the global `__subscribe_event__` is asked.
The check calls `gobj_user_has_authz(publisher, permission, kw_authz, channel)`
with `kw_authz = {"event": …, "__username__": …, "kw": <subscription kw>}`.

A refusal is logged as a WARNING (`MSGSET_AUTH`, *"No permission to subscribe
event"*, with `service`, `event`, `permission` and `username`). The
subscription is not made and **the channel stays open**: the peer keeps its
session and its other subscriptions, and it gets no events of the refused one.
An unsubscribe is never checked, because it removes only the channel's own
subscriptions. The peer still holds a refused subscription and withdraws it
(for example when a view closes): that is logged at info level (*"UNSUBSCRIBING
event never subscribed, its subscription was refused"*), not as an error.
Since 7.25.5 `C_IEVENT_SRV` counts the refusals of each channel, so that line
means what it says: a withdrawal that matches no subscription and was not
refused is a warning (*"UNSUBSCRIBING event matches no subscription of this
channel"*), with the gate on or off.

The check sees the subscription as the peer sent it, but the peer does not
choose how the framework delivers it: `C_IEVENT_SRV` keeps only
`__first_shot__` of its `__config__`, and removes every subscription of the
channel with force when it closes. Up to 7.25.4 a peer that held the
permission was able to subscribe with `__hard_subscription__`: the subscription
outlived the session and went to the next user of the channel, past this
check (see [`ievent.md`](../../../docs/doc.yuneta.io/api/gclass/ievent.md),
*What a peer may put in a subscription*).

How a gclass declares a guarded feed (a publisher with a `read` permission).
`C_NODE` declares its feed this way since 7.25.5: its five `EV_TREEDB_NODE_*`
are `EVF_AUTHZ_SUBSCRIBE`, and its `read` carries the alias, so with the gate
on the feed of a treedb asks what `nodes` and `node` ask:

```c
PRIVATE const char *read_alias[] = {"__subscribe_event__", 0};

PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----flag----alias-------items-----------description--*/
SDATAAUTHZ (DTP_SCHEMA, "read", 0,      read_alias, pm_authz_read,  "Permission to read nodes, and to subscribe to their events"),
SDATA_END()
};

event_type_t event_types[] = {
    {EV_TREEDB_NODE_CREATED, EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS|EVF_AUTHZ_SUBSCRIBE},
    …
};
```

`C_TRANGER` declares its realtime feed the same way since 7.25.5:
`EV_TRANGER_RECORD_ADDED` is `EVF_AUTHZ_SUBSCRIBE` and its `read` carries the
alias. The feed is published to every subscriber, so a subscriber keeps to its
own `rt_id` only with its `__filter__`. Up to 7.25.4, with the gate on, a user
without `read` was not able to run `open-rt`, but was able to subscribe to the event with
no filter and get every record of the feeds that other users opened, the
topics of a treedb included.

**Which public events carry the flag.** Every public output event of the SDK
(`EVF_PUBLIC_EVENT|EVF_OUTPUT_EVENT` in `kernel/`, `modules/` and `yunos/`),
and why it has the flag or not:

| GClass | Events | `EVF_AUTHZ_SUBSCRIBE` | Why |
|---|---|---|---|
| `C_NODE` | `EV_TREEDB_NODE_CREATED`, `_UPDATED`, `_DELETED`, `_LINKED`, `_UNLINKED` | yes, `read` | The nodes of a treedb: the data that `nodes` and `node` guard with `read`. |
| `C_TRANGER` | `EV_TRANGER_RECORD_ADDED` | yes, `read` (since 7.25.5) | The records of a topic: the data that `open-rt` and `open-list` guard with `read`. |
| `C_TASK_MANAGER` | `EV_TASK_CHANGED` | yes, the global `__subscribe_event__` | The whole record of a task, with its parameters. Its gclass names no permission with the alias. |
| `C_CONTROLCENTER` | `EV_PERMISSIONS_CHANGED` | no | It carries nothing: the client asks `my-permissions` again. |
| `C_PTY` | `EV_TTY_OPEN`, `EV_TTY_DATA`, `EV_TTY_CLOSE` | no | A console of the agent is a service named after the console, and a channel reaches it only when that name is in its `authorized_services` (a root role in practice). `C_PTY` has no permission of its own to ask. |
| `C_AGENT`, `C_AGENT22` | `EV_PLAY_YUNO_ACK`, `EV_PAUSE_YUNO_ACK` | no | The acknowledgement of a play or pause, the yuno's identity and state, no data. The agent's service is reached only by its operators. |
| `C_AGENT`, `C_AGENT22` | `EV_MT_COMMAND_ANSWER`, `EV_MT_STATS_ANSWER` | no | Declared public output, but never published: an answer is sent straight to the gobj that asked. |
| `C_PROT_HTTP_SR` | `EV_ON_OPEN`, `EV_ON_MESSAGE`, `EV_ON_CLOSE` | no | A protocol child, never a service: a peer cannot name it. |
| `C_POSTGRES` | `EV_ON_OPEN`, `EV_ON_MESSAGE`, `EV_ON_CLOSE` | no | Carries query results, but it is a child of `C_DBA_POSTGRES`, never a service. It has no permission table: a yuno that makes it a service must give it a `read`-like permission with the alias first, and then flag `EV_ON_MESSAGE`. |

The other `EVF_PUBLIC_EVENT` of the SDK are input events (`EV_MT_COMMAND`,
`EV_SEND_EMAIL`, …): they are injected, and a subscription to them is refused
before any authz (*"not PUBLIC or PUBLIC event"*). A publisher of a project
(the `db_history` yunos, for example) is guarded only when it flags its own
events and aliases a permission.

How a yuno turns the gate on (in its config, like `enable_command_authz`):

```json
{
    "yuno": {
        "enable_subscription_authz": true
    }
}
```

With the gate on, a user needs `read` on the publisher's service to subscribe,
the same role that already lets them run `nodes` and `node`. The gate needs a
running `C_AUTHZ` role model, like the command gate: the default checker is
fail-closed and refuses every flagged subscription without one.

`EVF_AUTHZ_INJECT` (`__inject_event__`) is still declared only (§8.4).

The regression test is
[`tests/c/c_subscription_authz`](https://github.com/artgins/yunetas/tree/7.48.0/tests/c/c_subscription_authz).
Three `C_IEVENT_CLI` connect to a `C_IEVENT_SRV` over loopback and cover four
cases: gate off → subscribed, gate on without `read` → refused and logged,
an event without the flag → subscribed, and gate on with `read` → subscribed,
with the checker asked for `read`. It runs the cases against a test publisher,
against a real `C_NODE` (`EV_TREEDB_NODE_UPDATED`) and against a real
`C_TRANGER` (`EV_TRANGER_RECORD_ADDED`). The feed then reaches only the
accepted subscriptions.

**The stats check, gated opt-in (`enable_stats_authz`).** The global authzs
`__read_stats__` and `__reset_stats__` were declared and asked by nothing
up to 7.33.0: any session of a service read its stats and reset them
(`EV_MT_STATS` with the stats name `__reset__`), also with
`enable_command_authz` on. `C_IEVENT_SRV` asks them now, at the entry of a
peer's stats request (`stats_permission_refused()`), when the yuno sets
`enable_stats_authz` -- an `SDF_RD` boolean of `c_yuno`, default `"0"`, like
the other two gates:

```json
{
    "yuno": {
        "enable_stats_authz": true
    }
}
```

A read needs `__read_stats__` in the service. A reset needs it and
`__reset_stats__`. Without them the request is answered `-403` and logged
(WARNING, `MSGSET_AUTH`, one per channel and 10 s). The yuno's own
`gobj_stats()` is never gated. It is a gate of its own, and not
`enable_command_authz`, so that turning it on is a decision: a role that
holds only `__execute_command__` loses its stats. The regression test is
`tests/c/c_ievent_srv_stats_authz`.

### 4.7 Where authz **is** enforced today

Two paths, in priority order:

1. **The framework command gate** — when the yuno sets
   `enable_command_authz` TRUE (§4.5), every `SDF_AUTHZ_X` command from an
   external `src` is checked. This is the canonical path. For new services
   with a `C_AUTHZ` role model, use it instead of per-handler checks.
2. **The subscription gate** — when the yuno sets `enable_subscription_authz`
   TRUE (§4.6), every external subscription to an `EVF_AUTHZ_SUBSCRIBE` event
   asks the publisher's permission aliased `__subscribe_event__`.
   **The stats gate** is the same for a peer's stats request: with
   `enable_stats_authz` TRUE (§4.6) it asks `__read_stats__`, and
   `__reset_stats__` for a reset.
3. **Custom code inside specific gclasses** that calls `gobj_user_has_authz`
   directly. Examples worth knowing about:
   - Inside `C_AUTHZ`'s own commands (you cannot list users without
     authority over the auth service itself).
   - Inside `auth_bff` for things like cookie-domain validation
     ([`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c) Host-vs-Domain matching).
   - The MQTT broker's per-group publish/subscribe ACL (a topic-pattern model
     in the broker's own treedb, not `gobj_user_has_authz` — see the
     `mqtt_broker` doc's *Authorization* section).

If a yuno has **no** `C_AUTHZ` role model and you still need a command gated
right now, add an explicit `gobj_user_has_authz` call at the top of that
handler rather than turning on the (fail-closed) global gate.

### 4.8 Per-instance config keys (`authz.*`)

The `C_AUTHZ` gclass reads a small set of attrs at boot (see
[`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c) `attrs_table`):

| Key                       | Status                | Purpose                                                                                  |
|---------------------------|-----------------------|------------------------------------------------------------------------------------------|
| `Authz.master`            | bool, default `false` | Whether this instance owns the authz treedb (writer) or follows another (reader). **The service never sets it**: an empty `tranger_path` only builds the path, and the directory is created only by a master. Without it, a store that does not exist yet gives *"No authz db, authz only to local access"* and no treedb. A store that another yuno owns is opened as a READ-ONLY replica, and the replica follows the users and the roles that the owner writes (7.34.57+, see [§2.7 of the treedb chapter](#treedb-replica-follows)). The agent says `'Authz.master': true` in its `main.c`. |
| `Authz.authz_service`     | preferred             | Service name under which to build/look up the authz tree. Empty → defaults to `yuno_role`. |
| `Authz.authz_yuno_role`   | **`SDF_DEPRECATED`**  | Legacy alias for `Authz.authz_service`. Fallback at [`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c) — only read if `authz_service` is empty. New configs must use `Authz.authz_service`. |
| `Authz.tranger_path`      | optional              | External tranger storage path (when sharing the authz treedb across instances).          |
| `Authz.accepted_clients`  | list (or a text), default `[]` | Clients of the identity provider (the token's `azp`) whose login tokens open a session. Empty: any. New in 7.45.0. See §3.4. |
| `Authz.max_token_age`     | int, default `0`      | The maximum age, in seconds (`now - iat`), of a login token that opens a session. `0`: no limit (7.30.14+). |
| `Authz.token_age_exempt_users` | list, default `[]` | Users (the token's `email`) whose token `max_token_age` does not check (7.30.14+). |
| `Authz.trust_peer_ip`     | bool, default `true`  | A peer with no token and no password logs in by its address (`127.0.0.*` as `yuneta`, or `allowed_ips`). `false` in a yuno behind a proxy on the same host (7.30.15+). See [§4.2](#yuno-auth-login-by-address). |
| `Authz.allow_anonymous_in_localhost` | bool, default `false` | With it `true`, a peer logged in by its address can name ANY user, with no password. Leave it `false`. See [§4.2](#yuno-auth-login-by-address). |
| `Authz.max_password_failures` | int, default `5` | Failed password logins of one user from one address checked with no wait. Then each next one waits. `0`: no brake. See below. |
| `Authz.password_failure_wait` | int, default `1000` | Milliseconds of the first wait. Each failure after it waits twice the one before. |
| `Authz.password_failure_max_wait` | int, default `60000` | Milliseconds of the longest wait. The failures of a pair are forgotten ten times this after the last one. |
| `Authz.max_password_failure_records` | int, default `10000` | Pairs (user, address) kept in memory. A full table forgets the oldest failure. `0`: no limit. |
| `Authz.deny_wins` | bool, default `false` | `true`: a `deny` of a role (of the permission asked, or of `*`) refuses the check whatever grant the user holds. `false`: the order of the roles decides, and a deny not applied is said in a WARNING. See [§4.1](#authz-scoped-permissions). |
| `Authz.keep_periods` | dict, default `{}` | How many years of logins stay, besides the current one (7.45.0+): `{"users_accesses": 5}`. Empty: all of them. With `Authz.archive_directory` the older ones are archived and not deleted. See [`C_AUTHZ`](../../../docs/doc.yuneta.io/api/gclass/auth.md). |
| `Authz.on_critical_error` | int, default `2` (`LOG_OPT_EXIT_ZERO`) | What a failure of the authz store does to the yuno. `2`: a write the store refuses (a full disk) exits with code 0, and so does a store that is there and does not open at start up. `0`: a refused write is ONE ERROR and the logins go on, and a store that does not open puts the yuno in the *local access only* mode (below). The agent and agent22 set `0` in their `main.c` (`'Authz.on_critical_error': 0`): their store is secondary to their role. Set in the config only. |

**The brake of the password logins.** A password is for an MQTT device (a
human account logs in with a token), and each check of one is a PBKDF2 inside
the loop of the yuno, some 4.5 ms. `C_AUTHZ` counts the failed password
logins of each user from each address (an ipv6 by its /64). The first
`max_password_failures` are checked at once. From then on a login of that
pair is checked only when a wait has ended (1 s, 2 s, 4 s ... up to a
minute), and refused without a check in between, the right password too
(*"Too many failed logins, try again later."*). A login that passes forgets
the failures. A login with a token and the login by the peer's address are
not counted. To change the defaults, in the config of the yuno:

```json
"global": {
    "Authz.max_password_failures": 5,
    "Authz.password_failure_wait": 1000,
    "Authz.password_failure_max_wait": 60000,
    "Authz.max_password_failure_records": 10000
}
```

It is by user AND address so that the failures of an attacker do not keep
out a device that logs in from elsewhere. Behind a proxy on the same host all
the peers have one address, and there they do, for a minute at most after the
last one. A device with a wrong password ends at one check a minute, so after
`set-user-pwd` it can take a minute to log in. And a connection of
`C_IEVENT_SRV` takes ONE identity card: after a refused one, the next closes
it. The detail is in the page of the gclass (`C_AUTHZ`, *The brake of the
password logins*).

**A store that is there and does not open** (its `__timeranger2__.json`
corrupt, or empty or missing in a replica) is decided by
`authz.on_critical_error`. With the default the yuno exits with code 0. With
`0` (the agents) it logs ONE ERROR, *"The authz db cannot be opened, authz
only to local access"*, and goes on in the same *local access only* mode as a
`C_AUTHZ` whose store directory does not exist (*"No authz db, authz only to
local access"*). In that mode (7.30.21+):

- The local user `yuneta` has every permission, and so has the yuno asking
  itself (an internal call: no `__username__` nor `__md_iev__` in the kw,
  from a gobj with no user of its own). The agent's own `open-treedb` at
  start up is asked as `yuneta` (its gobj's `__username__`): it opens, and
  the agent listens.
- Any other user has none: ONE WARNING for each question, *"Authz only to
  local access: only yuneta has permissions"*.
- No login token is validated (no `jwks` key is loaded), but the operator
  assertions are: `assertion_jwks` are config keys, loaded whether the store
  opens or not. So an agent22 whose replica does not open still runs the
  commands its controlcenter forwards, except the ones that ask a permission
  (a console, a treedb operation) for an operator that is not `yuneta`. An
  assertion whose `sub` is `yuneta` (an operator who entered the
  controlcenter from the local IP of its host) has every permission.

For example, the agent with its authz store corrupt:

```json
"global": {
    "Authz.master": true,
    "Authz.on_critical_error": 0
}
```

```bash
ycommand -c 'list-yunos'      # ws://127.0.0.1:1991, yuneta: every permission
```

Up to 7.30.20 every permission of the mode was asked to the treedb that was
not there, and refused with an ERROR with a stack: the agent exited with
code 0 at its `open-treedb`, and agent22 refused every forwarded command. The
page of [`C_AUTHZ`](../../../docs/doc.yuneta.io/api/gclass/auth.md) has the
whole table, and `tests/c/authz_login` pins it.

The prefix names the service, and the case of its letters does not
matter: `authz.*` works too. The table uses `Authz.*`, as
[`yuno_agent/src/main.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/main.c)
does.

There is also a JWKS migration analogous to §2.5:

| Key                       | Status                | Purpose                                                          |
|---------------------------|-----------------------|------------------------------------------------------------------|
| `Authz.jwks`              | preferred             | Array of full JWK objects (the standard format). The `kid` of each is the issuer (`iss`) of its tokens. A `kid` of `*` is refused with an ERROR and not loaded (new in 7.30.18, and it verified no token since 7.2.0). Example: [the login keys](../../../docs/doc.yuneta.io/api/gclass/auth.md#authz-jwks). |
| `Authz.jwt_public_keys`   | legacy                | Older `iss` + `pkey` (raw PEM) tuple. Superseded by `Authz.jwks`. Drop from new configs. |

**Gotcha:** if you use the deprecated `authz.authz_yuno_role`, the
controlcenter will silently reject the agent's identity card ("User not
exist") — the JWT validates fine but the user→service mapping returns
empty. Both spellings reach [`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c) but the deprecated one
generally lags behind in coverage. Always prefer `authz.authz_service`.

### 4.9 Output events: a subscriber can refuse a login

`C_AUTHZ` publishes three events. They are how a service learns about the
users reaching it, and they are the **only** hook it gets on the login path:

| Event                  | Published from                    | Payload                                                        |
|------------------------|-----------------------------------|----------------------------------------------------------------|
| `EV_AUTHZ_USER_NEW`    | `mt_authenticate()`, unknown user | `username`, `dst_service`                                       |
| `EV_AUTHZ_USER_LOGIN`  | `mt_authenticate()`, authenticated| `username`, `dst_service`, `user`, `session`, `services_roles`, `jwt_payload` |
| `EV_AUTHZ_USER_LOGOUT` | the session's `EV_ON_CLOSE`       | `username`, `user`, `session`                                   |

Three keys are not always there:

- **`jwt_payload`** is present only when the login came with a token. A login
  by password, or by the peer address alone (`allowed_ips`), has no payload,
  and the key is left out (it is not `null`). Up to 7.30.26 such a login
  published an EMPTY kw, so a subscriber read no `username`.
- **`session`** of `EV_AUTHZ_USER_LOGOUT` is left out when the session was
  dropped before its channel closed (`max_sessions` reached, `logout-user`).
  Up to 7.30.26 that close also published an EMPTY kw.
- **`user`** and **`session`** of `EV_AUTHZ_USER_LOGOUT` are left out when the
  user was deleted with the session open (7.45.0+). Up to 7.44.5 that
  close published nothing, and it logged the ERROR *"User not found"*.
- **`session`** is `{"id", "channel_gobj"}`, with `"sid"` (the session of the
  IdP, `""` when the token names none) for a login with a token. Its `id` is
  the session of ONE connection, the `__session_id__` of its channel, not the
  `sid` (it was the `sid` up to 7.33.0, for a login with a token).

So read `username` (always there) and test the optional ones:

```c
PRIVATE int ac_user_login(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *username = kw_get_str(gobj, kw, "username", "", KW_REQUIRED);
    json_t *jwt_payload = json_object_get(kw, "jwt_payload");  // NULL without a token
    if(jwt_payload) {
        // a login with a token: its claims are here
    }
    KW_DECREF(kw)
    return 0;
}
```

The test is `tests/c/authz_login/test_authz_login.c` (cases 4, 15 and 16).

**`EV_AUTHZ_USER_LOGIN` is not a notification — it is a veto point.**
`mt_authenticate()` checks what `gobj_publish_event()` returns, and answers
`result: -1` ("Some subscriber refusing user") when the return is negative. A
subscriber that cannot accept the user therefore **denies the login**. The
framework NAKs the identity card and drops the peer. Before this change the
publish discarded its return value. A service that cannot register the user
had no way to say so, and the user entered anyway. See the CHANGELOG for the
release that changed it.

Consequences worth knowing before you write an action for this event:

- **Returning a negative value from your action denies the login.** Every
  in-tree subscriber (`c_agent`, `c_mqtt_broker`) returns 0.
  An out-of-tree gclass that returns negative for unrelated reasons will start
  locking users out.
- **The checked value is the *sum* of the subscriber returns**, not "any
  negative". With several subscribers, a `-1` and a `+1` cancel out.
- **A subscriber holding `__own_event__` short-circuits** the accumulation
  ([`gobj.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.c#L9204) breaks before `ret += ret_`), so its refusal is never seen.
- **Refusing is safe for the peer.** `c_ievent_cli` drops the transport on the
  NAK, and `c_tcp` reconnects with its backoff, so a refused agent returns.
  That is what makes "refuse until I can register the user" a valid answer
  and not an outage.

There is no in-tree refuser since 7.25.14. The one there was,
`c_controlcenter`'s `ac_user_login()`, refused every login that arrived
before its `treedb_controlcenter` opened in `mt_play()` (the `authz` service
is `autoplay: true` and authenticates from boot), because it was not yet able to
copy the user into a `users` topic of its own. Nothing ever read that topic --
the users are the `authz` store's -- so the topic, the subscription and the
refusal are gone, and so are the *"Treedb Controlcenter not ready"* warnings
a control-center restart used to log while its agents reconnected.

---

### 4.10 Role/permission hardening backlog (final phase)

**Status: deferred by decision (2026-07-24).** The fleet runs today with
authorization almost entirely *off*. Authentication decides who enters, and
almost nothing decides what they can do. To enable it is a **single final
phase**: define a role→permission matrix, create users with those roles, then
enable the gates. Until then this is a **living inventory**. Record here every
place that needs a role or permission check, as you find it, so that the final
phase has a complete punch list. Do **not** enable the gates one by one,
because a half-applied matrix locks out working operators. Land the whole
matrix at one time.

Points found so far (verified this session unless noted):

1. **`enable_command_authz` is OFF on every node** (attr absent). With it off,
   the per-command `SDF_AUTHZ_X` gate in
   [`command_parser.c`](../../../kernel/c/gobj-c/src/command_parser.c) never
   fires (see [§4.5](https://doc.yuneta.io/yuno-auth#id-4-5-the-command-authz-check-re-armed-gated-opt-in)), so
   **any principal the node authenticates can run the entire agent surface** —
   `install-binary`, `update-binary`, `kill-yuno`, `deactivate-snap`,
   `create/delete-realm`, `command-yuno`, configs, … Fix in the final phase:
   set `enable_command_authz` + give each `SDATAAUTHZ` command a permission and
   map roles to it.

   **What the node authz list governs today, with the gate off, is not only
   `open-console`.** A command that calls `gobj_user_has_authz()` ITSELF is
   checked regardless of the gate, and `C_NODE` — every treedb — does exactly
   that, in EVERY command that reads or writes the treedb (since 2026-09-15:
   before, only `nodes` asked `read`, and `node`, `link-nodes`, `import-db`
   and the snaps asked nothing). The table is in
   [`YUNO_TREEDB.md`](YUNO_TREEDB.md) §3.6. So the treedb surface of every
   yuno is already fail-closed per user, while the agent's own control plane
   is wide open — the inverse of what an operator expects. Verified 2026-08-12 by
   a test operator (point 3): every topic of `treedb_system_schema`
   answered `-403 No permission to 'read'` until they were given a role in
   THAT yuno's `C_AUTHZ`. The matrix must cover the per-yuno treedb
   permissions, not only the agent commands, and until it does an operator
   needs a role in each yuno whose schema or data they are to touch.

2. **The controlcenter's `command-agent` is not scoped per node/tenant.**
   `cmd_command_agent` ([`c_controlcenter.c`](src/c_controlcenter.c)) checks
   only the flat `command-agent` permission on the CC. A holder can then
   address **every agent registered on that CC**. The artgins CC is a
   **multi-tenant hub**: the nodes of several customers, a cluster of about
   15 nodes, single boards and more. One CC-root operator therefore reaches
   every node of every tenant. This needs a role and permission model that
   scopes which agents and tenants a CC role can `command-agent`, and which
   cmd2agent verbs it can forward.

3. **Seed admins are god-mode and immutable.** `yuneta`,
   `yuneta_admin@artgins.com` (and the CC's `owner`) carry
   `realm_id:* service:* permission:*`. The matrix needs granular roles *below*
   root, for example read-only observer, deploy-only, console-only (kitchen)
   and lifecycle-only, so that day-to-day operators are not root.
   A test operator is the concrete test case. They are CC-root but not in
   the node authz, so today, with the gate off, they have full node management
   without `open-console`. The matrix must decide what they get per node.

4. **`ac_mt_command` on the client side trusts the peer's asserted identity**
   (empty `Check AUTHZ` banner in
   [`c_ievent_cli.c`](../../../kernel/c/root-linux/src/c_ievent_cli.c) — see
   [`IPC.md`](IPC.md) §4.7). A node therefore fully trusts whatever
   `__username__` the controlcenter it dialled asserts. That is load-bearing:
   the CC's authentication must be airtight, because every node delegates
   authorization of the operator to it. Under a seal the CC is the only door, so
   this trust is the fleet's whole perimeter. And it rests on the TLS of that
   link: since 7.30.4 the agents trust only the CC's own certificate
   (`certs/controlcenter.crt`, key on the CC's machine, ports 1988/1989). Up to
   7.30.3, they trusted `yuneta_agent.crt`, which every agent serves.
   **Since 7.30.10 the CC knows each node by its agent's own key** (client
   certificate of the link, pinned per node uuid by an operator,
   `accept-node`), and since 7.30.11 that key is the agent's login: no token
   of the IdP. Since 7.31.15 an operator can also open an enrollment for some
   minutes (`open-enrollment`): the CC then accepts by itself the key of a
   node with no key accepted, never one that replaces an accepted key. The token every agent of before shares opens an agent's
   session only (role `agent`, no command).
   **Since 7.30.9 a node verifies the operator itself**: the CC signs an
   operator assertion for each command it forwards
   (`__operator_assertion__`, ES256, `aud` = the node uuid, `sub` = the
   operator, 60 s, key `operator_assertion_key` on the CC's machine, only to
   an agent whose identity card says `knows_operator_assertion`), and the
   agent (`verify_operator`, on in its `main.c`) verifies it with
   `Authz.assertion_jwks` and takes the `sub` as `__username__`. A command
   with no assertion is of the principal `controlcenter`. A bad one is
   refused. The operator's login token never leaves the CC, and an
   assertion is good on one node only, so a taken node cannot replay it
   anywhere -- the reason 7.30.6's design (the CC forwarding the login
   token, `send_operator_jwt`) was never switched on and was removed. What
   it does NOT do: protect a node from a CC that is taken, which can sign
   for anyone (as it can also say anyone in `__username__`). Until the matrix
   (points 1-3) exists, a verified identity matters only to what checks it
   already (the treedb commands, `open-console`).

5. **`command-agent` / `command-yuno` forward unchecked keys** ("WARNING:
   parameter's keys are not checked"). Once the gate is on, the forwarded
   `cmd2agent`/inner command is authz-checked at the destination — but confirm
   nested `command-agent … cmd2agent="command-agent …"` chains re-evaluate authz
   at each hop, not only at the first.

6. **`seal-node` / `unseal-node` / `node-seal-status`** (proposed, see
   [`NODE_SEALING.md`](NODE_SEALING.md) §3) must be authz-gated to a dedicated
   role — sealing/unsealing is the highest-privilege operation on the box.

7. **`C_IEVENT_SRV` cross-service gate** already checks `dst_service` against the
   `services_roles` SET, but a test gap was noted (see the project memory /
   `c_ievent_srv`). The final phase must close it and add the service-level
   roles to the same matrix.

8. **`open-console` is currently the whole per-node boundary** and it is a
   single flat permission: a root shell, or nothing. Since 7.45.0 a role gives
   it alone, `agent-console` ([Who can open a console](#agent-console)), with
   no other command of the agent. Nobody has it until an administrator links
   it.

9. **A yuno with NO `C_AUTHZ` service is fail-closed for everyone** — the
   inverse failure of point 1, and it hides in plain sight. `authz_checker()`
   opens with `gobj_find_service_by_gclass(C_AUTHZ)` and denies when it finds
   nothing, so a yuno that never declared the service refuses every
   `gobj_user_has_authz()` command to every principal, `root` included. Found
   2026-08-25 on internal yunos of an application, with loopback listeners
   only, so SSH was the only remaining way in. Fixed there by
   declaring the service as a FOLLOWER of the node's authzs store. **For the
   matrix this means the inventory is per YUNO, not per node**: a role is
   worth nothing in a yuno that has nobody to read it. Detail and the sealing consequence in
   [`NODE_SEALING.md`](NODE_SEALING.md) §5.5.

10. **How an SPA user acts on an INTERNAL yuno is undecided**, and the default
    answer bypasses the matrix entirely. Today the working pattern
    (an application gate, `gate_device` in this example)
    is `public_services: ['__top_side__']`: the SPA opens a session straight to
    the yuno and calls, for example, `set-output`, which carries no
    `gobj_user_has_authz()` guard, so the authenticated session IS the
    permission, and the gate of point 1 never sees it. The alternative is
    `command-yuno` through the agent, which does reach the yuno's `C_AUTHZ`
    with the real operator identity (measured 2026-08-25). The matrix has to
    say which door application actions use, or it will keep being decided one
    app at a time. See [`NODE_SEALING.md`](NODE_SEALING.md) §5.5.

11. **The treedb feed follows the subscription gate, not `read` alone.**
    `C_NODE` asks `read` in its commands with or without a gate (point 1),
    but the `EV_TREEDB_NODE_*` feed asks it only when the yuno sets
    `enable_subscription_authz` (§4.6). With that gate on, every GUI that
    subscribes to a treedb needs `read` on that treedb's service for its user:
    the gobj-ui treedb views (`C_YUI_TREEDB_TOPICS`,
    `C_YUI_TREEDB_TOPIC_WITH_FORM`, `C_YUI_TREEDB_GRAPH`), gui_treedb, the
    treedb views of gui_agent, and the app GUIs built on them (two
    applications). The realtime feed of a `C_TRANGER` (`EV_TRANGER_RECORD_ADDED`)
    follows the same gate since 7.25.5, and a GUI that streams a topic with
    `open-rt` needs `read` on the tranger's service. A gclass of a project
    that re-publishes the feed under its own service (the `db_history` yunos)
    is its own publisher: it is guarded only if it flags its events and
    aliases a permission (see the table in §4.6).

When the final phase runs: author the matrix (roles × permissions ×
realm/service scope), provision users, set `enable_command_authz` and
`enable_subscription_authz` on the agents
and scope `command-agent` on the controlcenters, then re-verify the
[§2.1 access doors](NODE_SEALING.md) with a *non-root* role to
confirm that the boundary works.

---

## 5. `C_AUTHZ` commands (user / role CRUD)

The `command_table` at [`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c) declares them. These are the names:

| Command            | Purpose                                                       |
|--------------------|---------------------------------------------------------------|
| `help`             | List commands                                                 |
| `authzs`           | Authz help                                                    |
| `list-jwk`         | JWKS keys cached by libjwt                                    |
| `add-jwk`          | Add a JWK to the running set (until the yuno restarts: the persistent set is the config's `Authz.jwks`) |
| `remove-jwk`       | Remove a JWK from the running set (until the yuno restarts)   |
| `users`            | List users                                                    |
| `accesses`         | List `users_accesses` audit rows                              |
| `create-user`      | Create a user row                                             |
| `enable-user`      | Flip `disabled=false` (writes that column only)               |
| `disable-user`     | Flip `disabled=true` (writes that column only) and drop the user's sessions |
| `delete-user`      | Remove a user row (`force=1` to delete one that holds roles. Immutable users are never deleted) |
| `check-user-pwd`   | Verify a password against credentials                         |
| `set-user-pwd`     | Set a user's password                                         |
| `roles`            | List roles                                                    |
| `user-roles`       | List a user's roles                                           |
| `user-authzs`      | Effective authzs of a user (after role inheritance)           |
| `set-max-sessions` | Bound concurrent sessions for a user (writes `max_sessions` only). With no `username`: the service default `max_sessions_per_user` |

All are declared with `SDF_AUTHZ_X`, requiring `__execute_command__` — enforced
only when the broker yuno sets `enable_command_authz` (§4.5). It is off by
default. **Besides that gate, C_AUTHZ asks a permission of its own, always**
(since 7.25.22): a command from a peer (its kw carries
the `__username__` of the entry gate) needs the permission of the users
treedb's C_NODE, `treedb_authzs`, as `link-nodes` does -- `read` to list
(`users`, `accesses`, `roles`, `user-roles`, `user-authzs`, `list-jwk`),
`create` for `create-user` (and `update` too when it links a role), `update`
for the rest of the writes (`update-user`, `enable-user`, `disable-user`,
`set-user-pwd`, `set-max-sessions`, `add-jwk`, `remove-jwk`, and
`check-user-pwd`, a password oracle), `delete` for `delete-user`. Without it:
`-403`, *"no permission to 'update' in service 'treedb_authzs'"*. Internal
calls (no `__username__`) are not asked. A yuno with **no** users treedb
(local access only: no JWT is validated there) answers `list-jwk` with the
keys of its config (`jwks`, empty unless the config sets it), which it never
uses to validate anything, and refuses `add-jwk` / `remove-jwk` to everybody.
Up to 7.25.22, any valid JWT was able to add a key there, and the key, never
used, leaked. A role
granting it:

```json
{"id": "user_admin", "realm_id": "*", "service": "treedb_authzs", "permission": "*"}
```

(`realm_id` is required in a role, `"*"` for any realm: without it the role is
refused by the schema.)

**The event doors.** `C_AUTHZ` also writes users from three input events that
no command guard sees: `EV_ADD_USER` (create or update, what `create-user`
sends itself), `EV_REJECT_USER` (drop the user's sessions, and write
`disabled` when the kw carries it) and `EV_IDP_USER_CREATED` (an IdP
provisioner created an account). A project's gclass sends them directly:

```c
gobj_send_event(priv->gobj_authz, EV_REJECT_USER,
    json_pack("{s:s, s:b}", "username", username, "disabled", 1), gobj);
```

On a READ-ONLY replica of the users store `EV_ADD_USER` and
`EV_IDP_USER_CREATED` return `-1` and write nothing. `EV_REJECT_USER` **fails
closed**: it drops the live sessions of the user whatever happens to the write
of `disabled` -- refused on a replica, or a failed append -- and returns `-1`
when that write did not happen (after 7.25.3, and before that the refused write left the user
connected, because the sessions were read from the write's `NULL` answer).

**A change of the master reaches the yunos that share its store** (7.34.57+).
A yuno with `"Authz.master": false` follows the store of its master. A role
that the master gives or takes away counts from the next request of the user.
When the master disables or deletes a user, each replica drops the sessions
that the user has in it, with one INFO: *"User disabled by the master of the
authz db, its sessions are dropped"*, or *"User deleted by the master ..."*. For
example, this command drops the sessions of alice in the main agent and in each
yuno that shares its store:

```bash
ycommand -c 'command-agent service=authz command=disable-user username=alice@example.com'
```

Up to 7.34.56 each replica kept the users and the roles that it read at its
start. A permission taken away in the master was still valid in the replica
until its next restart, and a user disabled or deleted kept its sessions there.

In an encrypted store the replica takes a rotation of the keys by itself. If it
cannot read a change of its master, it drops all its sessions and loads the
store again (7.46.0+). A store with a role that cannot be read does not open: a
replica tries again by itself, and a master does not. The detail is in the page of
the gclass (`C_AUTHZ`, *A yuno that only reads, and cannot read a change* and
*How to open a store that is closed*).

Agent-side: [`cmd_authzs_yuno`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c#L11317) ([`c_agent.c:11317`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c#L11317), registered as
`authzs-yuno` at [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c)) is the agent's wrapper to broadcast
authz data to all running yunos.

---

## 6. TLS

`ytls` (`kernel/c/ytls/`) is the runtime-selectable OpenSSL / mbedTLS
abstraction. Every TCP gclass gets a `ytls` pointer and a `use_ssl`
boolean. See [`IPC.md`](IPC.md) §6.6 for how TLS is hooked into the
gate stack.

The interesting operational machinery in production is **certificate
auto-sync**: keeping cert files fresh as [letsencrypt](https://letsencrypt.org/) rotates them.

### 6.1 cert_sync — overview

Driven by the agent. Periodically runs a "copy certs" command, diffs
the result, and broadcasts a reload event to every yuno if anything
changed. Yunos that hold TLS listeners reload from disk without
dropping live connections.

```
        agent's cert_sync_timer (default 900 s)
                │  every interval:
                ▼
        snapshot /yuneta/store/certs                ← before
                │
        run cert_sync_copy_cmd (sudo)                ← e.g. copy from
                │                                     /etc/letsencrypt
                ▼
        snapshot /yuneta/store/certs                ← after
                │
        diff before vs after
                │
        ┌───────┴────────┐
        │                │
   no change         changed
        │                │
        │                └─► publish reload-certs to every running yuno
        │                    │
        │                    ▼
        │                yuno's C_TCP_S re-reads its cert from disk
        │                without closing existing connections
        ▼
   last_check ← now
```

### 6.2 The agent's `cert_sync_*` attributes

[`c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c):

| Attribute               | Default                                          | Purpose                                  |
|-------------------------|--------------------------------------------------|------------------------------------------|
| `cert_sync_enabled`     | `1`                                              | Master enable (`write-attr`: at once)    |
| `cert_sync_interval_sec`| `900` (15 min)                                   | How often to check (`write-attr`: at once, floor 30) |
| `cert_sync_store_dir`   | `/yuneta/store/certs`                            | Directory the yunos read certs from      |
| `cert_sync_copy_cmd`    | `/usr/bin/sudo -n /yuneta/store/certs/copy-certs.sh` | Command run on every tick. Its exit 75 is reserved: `busy` |
| `cert_sync_copy_timeout`| `60000`                                          | Milliseconds that the command has to end. `0`: no limit |
| `cert_sync_last_check`  | `0`                                              | Unix ts, updated on tick                 |
| `cert_sync_last_action` | `0`                                              | Unix ts, updated when a change applies   |
| `cert_sync_last_result` | `""`                                             | `reloaded`, `reloaded (copy script reported error)`, `no-change`, `busy` or `copy-script-failed` |
| `cert_sync_failures`    | `0`                                              | Ticks whose copy command failed and changed nothing (`copy-script-failed`) |

`cert_sync_store_dir`, `cert_sync_copy_cmd` and `cert_sync_copy_timeout` are set
in the agent's configuration only (`SDF_RD`): the agent runs the command with
`/bin/sh -c` ([`run_process2_timeout()`](#run_process2_timeout), not `system()`),
and up to 7.25.21 `write-attr` was able to set it and persist it. The agent waits
for the command and does nothing else meanwhile. If the command does not end in
its time, the copy failed (`copy-script-failed`) and the agent goes on. The agent
cannot kill a script that `sudo` runs as root. That script goes on alone, and the
next ticks are `busy` until it ends. Up to 7.44.5 the agent waited with no limit. `cert-sync-now` and
`cert-sync-status` need the authz of a command (`SDF_AUTHZ_X`).

`cert_sync_enabled` and `cert_sync_interval_sec` take effect at once with
`write-attr`, and they persist. `0` stops the timer of the sync (INFO
`cert-sync disabled: timer stopped`), and then `cert-sync-now` runs no copy
and says `nothing done, cert_sync_enabled is 0`. `1`, or a new interval,
arms the timer again (INFO `cert-sync timer armed`). Up to 7.31.29 such a
`write-attr` changed nothing until the agent restarted. For example:

```bash
ycommand -S __yuno__ -c 'write-attr gobj=agent attribute=cert_sync_enabled value=0'
ycommand -S __yuno__ -c 'write-attr gobj=agent attribute=cert_sync_interval_sec value=600'
```

The exit code 75 of `cert_sync_copy_cmd` is reserved. The agent reads it as
`busy` (below), not as a failure. A command of your own must not exit with
75 for another reason.

On each tick the agent takes a snapshot of `cert_sync_store_dir`, runs the
command, and takes a snapshot again. Then it writes `cert_sync_last_result`:

| Value | When |
|---|---|
| `reloaded` | The certificates changed, and the agent sent `reload-certs` to every yuno. |
| `reloaded (copy script reported error)` | The same, but the command exited with an error. |
| `no-change` | The command exited with 0, and nothing changed. |
| `busy` | The command exited with 75: another run of `copy-certs.sh` holds its lock, and this run copied nothing. This is not a failure. The next tick copies. |
| `copy-script-failed` | The command exited with an error, and nothing changed. The agent adds 1 to `cert_sync_failures`. |

A run of `copy-certs.sh` lasts a few seconds. The agent counts the busy
ticks since the copy last ran past its lock (exit 0). A `cert-sync-now`
counts as a tick. A copy that fails is neither busy nor free, because it
can fail before it reaches the lock, so it does not end the count. At the
third busy tick (the lock was taken for 30 to 45 minutes with the default
interval), the agent logs one WARNING, `cert-sync: the copy command found
its lock taken at several ticks in a row`. No certificate is copied while
the lock is taken. When a copy exits with 0 again, the agent logs one
INFO, `cert-sync: the lock of the copy command is free again`, and the
count goes back to 0. A shorter streak logs neither. `cert-sync-status`
gives the count as `busy_ticks`. To find the processes that have the lock
open (the `<pid>` in `/proc/<pid>/fd/`), run as root:

```bash
find /proc/[0-9]*/fd -lname /run/yuneta-copy-certs/lock 2>/dev/null
journalctl -t copy-certs --since today
```

If the agent cannot read `cert_sync_store_dir`, or a `.crt` file in it, a
change there is not seen. The agent logs one WARNING, `cert-sync: cannot
read the store of certificates`, with the path and the `errno`, and one
INFO when it can read the store again.

For example, `cert-sync-status` shows the last value:

```bash
ycommand -c 'cert-sync-status'
```

The `data` of the answer:

```json
{
    "enabled": true,
    "interval_sec": 900,
    "store_dir": "/yuneta/store/certs",
    "copy_cmd": "/usr/bin/sudo -n /yuneta/store/certs/copy-certs.sh",
    "last_check": 1795287220,
    "last_action": 1795280011,
    "last_result": "busy",
    "failures": 0,
    "busy_ticks": 2,
    "deploy_hook_last_run": 1795280010
}
```

### 6.3 The `copy-certs.sh` script

The default `cert_sync_copy_cmd` runs, with `sudo -n`, the script that the
package ships:

```
/usr/bin/sudo -n /yuneta/store/certs/copy-certs.sh
```

The package installs it from `packages/templates/copy-certs.sh`. The
certbot deploy hook runs the same script as root. Root only reads the
certificates of `/etc/letsencrypt/live/<name>/`. The user `yuneta`
(`setpriv --reset-env`) compares each one with its copy in
`/yuneta/store/certs/<name>.crt`, `<name>.chain` or `private/<name>.key`.
It writes a file only when its content changed: all the changed files
of a certificate go to temporary files first, and then they move into
place, the key first and the `.crt` last. A move that fails puts the
moved files back. So an unchanged file keeps its
mtime, and the size and mtime snapshot of the sync sees no change. The
script says `Copied <name>` and runs `check-certs-validity.sh` only when
something changed.

To copy only some certificates, list their names in
`/yuneta/store/certs/certs.list`. The script trims the blanks around a
line, and a line can hold several names separated by blanks. Without that
file, or with an empty one, the script copies every directory of
`/etc/letsencrypt/live/`:

```text
# /yuneta/store/certs/certs.list
example.com
```

The script skips a name that is not `[A-Za-z0-9._-]`, starts with a dot or
has `..`, a `.pem` that does not resolve under `/etc/letsencrypt/`, and a
certificate whose destination file is a symbolic link. It says each one in
a line, and the other certificates go on. Two cases stop the script with
exit 1 and copy nothing: a symbolic link in place of `/yuneta/store/certs/`
or `private/`, and a `certs.list` that `yuneta` cannot read. A copy that
fails also gives exit 1, after the other copies. The agent's sync then
says `copy-script-failed`.

The sync runs the script with no option, and the agent waits for the
script to end. So the script never waits for its lock in that run. If
another run (the certbot hook, which passes `--wait`) holds the lock
`/run/yuneta-copy-certs/lock`, the script copies nothing and exits with
75. The sync then says `busy` (§6.2), and the next sync does the copy.
The lock is in a directory of root with mode `0700`, so no other user can
hold it.

Up to 7.31.29 this page told deployers to write their own script. But the
package ships the script, and each upgrade replaces it. Put a local choice
in `certs.list`, not in the script.

The `sudo -n` needs NOPASSWD in sudoers. That is a wide grant. See §8.10.
The script is a file of `/yuneta`, which `yuneta` owns, and root runs it.
So removing `sudo` does not make `yuneta` a privilege boundary (the page
`files-outside-yuneta` lists the files of this kind).

### 6.4 The reload broadcast

[`c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c): when the post-snapshot diff says "changed",
[`cert_sync_broadcast_reload()`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c#L26270) sends `command=reload-certs service=__yuno__`
to every running yuno via [`cmd_command_yuno()`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c#L9752), plus the local agent.

Yunos without TLS listeners ignore the event. Yunos with TLS handle it
at [`c_tcp_s.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_tcp_s.c) — re-read the cert paths configured in their
`crypto` attribute, swap the new cert into the listening context, leave
existing connections alone.

### 6.5 `cert-sync-now` and `cert-sync-status`

[`cmd_cert_sync_now`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c#L13508) ([`c_agent.c:13508`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c#L13508)) forces a tick immediately.
[`cmd_cert_sync_status`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c#L13536) ([`c_agent.c:13536`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c#L13536)) returns the full state:
`enabled`, `interval_sec`, `store_dir`, `copy_cmd`, `last_check`,
`last_action`, `last_result`, `failures`, `busy_ticks` (the ticks in a
row that found the lock of `copy-certs.sh` taken), plus a
`deploy_hook_last_run` timestamp read from
`/var/lib/yuneta/last-deploy-hook-run` if present. The comment of
`cert-sync-now` gives the result of its tick, for example
`cert-sync tick done: busy`.

`info-certs` (7.34.47+) lists the certificates of `cert_sync_store_dir`
and of `agent_certs_dir` (`/yuneta/agent/certs`), one row each: status,
`days_remaining`, whether the key is the key of the certificate, its
chain, and `used_by`, the yunos whose configuration names it. Its page is
`yunos/yuneta_agent.md` ("The certificates of the node").

### 6.6 How a yuno reads its cert paths

Direct from disk via its config. Example from
`batches/localhost/auth_bff.1801.json:26-27`:

```json
"crypto": {
    "ssl_certificate":     "/yuneta/store/certs/localhost.crt",
    "ssl_certificate_key": "/yuneta/store/certs/private/localhost.key"
}
```

The yuno does **not** know about cert-sync. It only reads these paths again
when `reload-certs` arrives. Cert-sync is the producer, and the `crypto` block
of the yuno is the consumer. They communicate only through the filesystem and
the reload event.

---

## 7. Per-project Keycloak realms

The convention from
[`auth_bff/README.md`](../auth_bff/README.md#deployment):
**one auth_bff instance per Keycloak realm**, **one realm per project**.

### 7.1 Project-realm mapping (known production state)

| Project           | Keycloak host                  | Realm name           | Notes                                              |
|-------------------|--------------------------------|----------------------|----------------------------------------------------|
| yunetas dev       | `auth.artgins.com`             | `artgins`            | Localhost dev batch, see `batches/localhost/auth_bff.1801.json`. |
| each application  | (per project, private repo)    | (per project)        | See the project's batches/.                         |

### 7.2 Bootstrap checklist for a new project

1. Create the realm in Keycloak (`<project>`).
2. Register the OAuth2 client of the BFF in that realm:
   - **Direct Access Grants: On.** `/auth/login` uses `grant_type=password`,
     the flow of the in-repo SPAs. A client without it refuses every login:
     Keycloak answers `unauthorized_client`, the browser gets the generic
     `auth_unexpected_error`, and the log line of §2.9 names the cause.
   - Public client (no client_secret), or confidential (with the secret in
     the BFF config).
   - Only if the BFF also serves `/auth/callback`: Standard Flow On, PKCE
     S256, and `Valid Redirect URIs` set to the SPA's callback.
   - Set `Web Origins` to the SPA's origin.
3. Write `yunos/c/auth_bff/batches/<host>/auth_bff.<port>.json`:

   ```json
   {
       "issuer":               "https://auth.<project>.example/realms/<realm>/",
       "client_id":            "<client_id>",
       "client_secret":        "",
       "cookie_domain":        "<project>.example",
       "allowed_redirect_uri": "https://<project>.example/auth/callback"
   }
   ```

4. Provision a TLS cert for `<project>.example` + `auth.<project>.example`
   under `/yuneta/store/certs/` (or however the project's `cert_sync_copy_cmd`
   delivers it).
5. `install-binary` + `create-config` + `create-yuno` for the auth_bff
   (see [`YUNO_LIFECYCLE.md`](YUNO_LIFECYCLE.md) §6.1, [`SCAFFOLDING.md`](SCAFFOLDING.md)
   §10.1).
6. If the project registers its users from the GUI, provision the IdP admin
   client too (§7.3). This client is a second one, and the checklist above does
   not create it.

### 7.3 The IdP admin client (`register-idp-user`)

`C_IDP_KEYCLOAK`
([`kernel/c/root-linux/src/c_idp_keycloak.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_idp_keycloak.c))
creates a user in Keycloak with one command: `register-idp-user`. The local
`authzs` user is written by `C_AUTHZ`, which subscribes to the event
`EV_IDP_USER_CREATED` that the command publishes.

NOTE: Before SDK 7.9.7 this command was a command of `C_AUTHZ`, and callers sent
it to the service `authz`. It is now a command of `C_IDP_KEYCLOAK`, and callers
send it to the service `idp`. `C_AUTHZ` answers what a user is allowed to do, but it does not
provision accounts. Declare the new service in the yuno config:

```
{
    'name': 'idp',
    'gclass': 'C_IDP_KEYCLOAK',
    'priority': 0,
    'default_service': false,
    'autostart': true,
    'autoplay': false,
    'kw': {}
}
```

The commands are neutral (`register-idp-user`, and not `register-kc-user`), and
so is the service name. A second identity provider comes as a second gclass
that serves the same commands. You select it in the configuration.

CAUTION: The `kc_*` attrs are persistent, and a yuno keeps them in the file
`<GCLASS>-<service>-persistent-attrs.json` of the realm. The gclass and the
service name are both part of that name, so the values that `set-kc-config`
wrote for `C_AUTHZ-authz` are not found by `C_IDP_KEYCLOAK-idp`, and the first
`register-idp-user` answers `kc_unavailable`.

**Move the six keys to the new file with the yuno stopped.** Move them, and do
not copy them: `C_AUTHZ` no longer declares the `kc_*` attrs, so a key left
behind logs *"GClass Attribute NOT FOUND"* at every start of the yuno. The
alternative is to run `set-kc-config` again, which needs the client secret
again and writes it on a command line.

```bash
D=/yuneta/realms/<realm>/<role>^<id>/data
python3 - "$D" <<'EOF'
import json, os, sys
d = sys.argv[1]
src = os.path.join(d, "C_AUTHZ-authz-persistent-attrs.json")
dst = os.path.join(d, "C_IDP_KEYCLOAK-idp-persistent-attrs.json")
old = json.load(open(src))
json.dump({k: v for k, v in old.items() if k.startswith("kc_")},
          open(dst, "w"), indent=4)
json.dump({k: v for k, v in old.items() if not k.startswith("kc_")},
          open(src, "w"), indent=4)
EOF
```

Then `view-kc-config` on the `idp` service reads the values back, with the
secret masked.

The command needs a **second** Keycloak client. The client of the SPA is not
enough:

| Client       | Type              | Used by            | Grant                |
|--------------|-------------------|--------------------|----------------------|
| SPA client   | public or confidential | auth_bff | `password` (`/auth/login`: Direct Access Grants On), and `authorization_code` with PKCE only for `/auth/callback` |
| admin client | confidential      | `C_IDP_KEYCLOAK`   | `client_credentials` |

The admin client needs a service account. That service account needs the
`manage-users` role of the `realm-management` client of the same realm. Without
this role, Keycloak refuses the call that creates the user.

The tokens of the admin client also need the admin API of the realm in their
audience, that is `<kc_base_url>/admin/realms/<realm>` in the claim `aud`. On
Keycloak 26.8.2 the client scope `kc-admin-api` adds it. Give that scope to the
admin client as a default scope. `C_IDP_KEYCLOAK` asks for its token with no
`scope` parameter, so the token carries only the default scopes of the client.
Without the scope, the admin API answers 401 to every call and Keycloak writes
nothing in its log. The command then answers `kc_token_refused`, as for a wrong
secret. The `kcadm.sh` command that adds the scope is in the page of
[`C_IDP_KEYCLOAK`](../../../docs/doc.yuneta.io/api/gclass/auth.md).

NOTE: Do not use token introspection to find this cause. Keycloak 26.8 answers
`active: false` when the client that asks is not in the audience of the token,
also for a good token. Decode the payload of the token and read `aud` instead.

CAUTION: Give this client only to a consumer that you trust with the realm. The
`manage-users` role is realm-wide. The service account can create, change and
delete every user of the realm, and not the users of one application only. In
Keycloak a user belongs to the realm, and not to a client.

An account that `register-idp-user` creates can therefore authenticate against
every client of the realm. The authorization does not travel with it. Each
`C_AUTHZ` refuses a JWT when its username has no node in the local `users`
topic, and it answers *"User does not exist"*. `register-idp-user` writes that
local node only in the yuno that runs the command. If the node is there and
disabled, it stays disabled: use `enable-user` to enable it.

Give one client to each consumer, and name it `user-provisioner-<consumer>`.
The name starts with the function, because the scope is the realm. The suffix
names the holder of the secret. Then one node that leaks its secret costs one
disabled client, and the admin events of Keycloak name the service account that
created each account.

`C_IDP_KEYCLOAK` makes three calls to Keycloak, always in this order:

1. `POST /realms/<realm>/protocol/openid-connect/token`, with
   `grant_type=client_credentials`. The token stays in memory until it expires.
2. `POST /admin/realms/<realm>/users`, with the required actions
   `UPDATE_PASSWORD` and `VERIFY_EMAIL`. The new account has no password. After
   status 201, the gclass publishes `EV_IDP_USER_CREATED`, and `C_AUTHZ` writes
   the local authz user with the role that the caller gave. A subscriber that
   returns a negative value makes the answer carry the warning
   `authz_write_failed`.
3. `PUT /admin/realms/<realm>/users/<id>/execute-actions-email`, with
   `client_id=<kc_email_client_id>` and `redirect_uri=<kc_redirect_uri>`.
   Keycloak sends the invitation email, and the user sets the password there.

The realm must have an SMTP server. If the realm has no SMTP server, call 3
fails. Then the answer carries the warning `email_send_failed`: the account
exists, but nobody receives the invitation.

The redirect URI must be a valid redirect URI of `kc_email_client_id`. Keycloak
refuses call 3 when that URI is not registered in that client.

One connection to Keycloak is shared, and the requests are serialized. A
request waits in a queue of 32 places.

**The configuration.** Six persistent attrs hold it. `set-kc-config` writes the
attrs that you pass, and `view-kc-config` reads them back with the secret
masked. The defaults are empty on purpose: no identity is in the code, and none
is in a committed config.

| attr                     | Example                      | Note                                                          |
|--------------------------|------------------------------|---------------------------------------------------------------|
| `kc_base_url`            | `https://auth.example.com`   | Keycloak 17 and later have no `/auth` prefix                   |
| `kc_realm`               | `example`                    | The realm where the accounts are created                       |
| `kc_admin_client_id`     | `user-provisioner-example`   | The confidential client                                        |
| `kc_admin_client_secret` | (the secret)                 | Persistent, and masked in `view-kc-config`                     |
| `kc_email_client_id`     | `app.example.com`            | The SPA client that the invitation email links to              |
| `kc_redirect_uri`        | `https://app.example.com/`   | Where the invitation sends the user after the password change  |

`kc_crypto` holds the TLS configuration of these outbound calls. By default it
verifies the certificate against the system CA. For a private CA, or for
mbedTLS, give it `ssl_trusted_certificate`. `kc_timeout_ms` (30000) is the
watchdog of one round trip.

**The authz gates.** Every command calls `gobj_user_has_authz` itself, so all
of them are enforced with `enable_command_authz` OFF (§4.5). There are three
permissions, and they belong to the service `idp`:

| permission          | Gates                                                        |
|---------------------|--------------------------------------------------------------|
| `configure-kc`      | `set-kc-config`, `view-kc-config`                             |
| `register-idp-user` | `register-idp-user`                                           |
| `manage-idp-users`  | `list-idp-users`, `get-idp-user`, `update-idp-user`, `delete-idp-user`, `send-idp-user-actions` |

Creating an account and deleting one are different permissions on purpose: an
operator who registers people does not have to be able to delete them. A role
with permission `*` on service `*` passes all three.

**The error codes.** The answer carries a stable `error_code`:

| `error_code`          | Cause                                                                             |
|-----------------------|-----------------------------------------------------------------------------------|
| `no_permission`       | The caller does not hold the permission the command needs                          |
| `invalid_email`       | The `email` parameter is empty, or it has no `@`                                   |
| `invalid_user_id`     | The command needs `user_id`, and it is empty or not one (see below)                |
| `nothing_to_update`   | `update-idp-user` was called with no field to change                               |
| `unknown_role`        | The `role` of `register-idp-user` is not in `treedb_authzs`                        |
| `kc_unavailable`      | No configuration, or Keycloak is unreachable, or Keycloak answered 5xx             |
| `email_send_failed`   | `send-idp-user-actions` only: Keycloak answered 500, because its SMTP server is not configured or refused the email. The account did not change |
| `kc_token_refused`    | Keycloak refused the client credentials (401 or 403): wrong secret, no `manage-users` role, or no admin API in the token audience (`kc-admin-api`) |
| `user_not_found`      | Keycloak answered 404: no account with that `user_id`                              |
| `user_already_exists` | Keycloak answered 409                                                              |
| `kc_validation_error` | Keycloak refused the data (4xx). The comment carries the Keycloak `errorMessage`   |
| `kc_timeout`          | The round trip was longer than `kc_timeout_ms`                                     |
| `kc_busy`             | More than 32 requests are in the queue                                             |

An unconfigured `C_IDP_KEYCLOAK` answers `kc_unavailable` with the comment
*"Keycloak admin is not configured (run set-kc-config)"*. The queue drains
without a call to the network.

When the account is created, the result is 0. Then a `warning` field can carry
`email_send_failed` or `authz_write_failed`. Both warnings tell you the same
thing: the Keycloak account exists, but the second half is incomplete.

The recipe is §9.7.

### 7.4 Manage the accounts

`register-idp-user` creates one account. These five read and change what is
already in the realm, so an operator does not have to open the Keycloak web
console. All of them need the `manage-idp-users` permission, all of them answer
asynchronously, and all of them go through the same queue and the same shared
connection as the registration.

| Command                 | Keycloak call                                             | Answers                          |
|-------------------------|-----------------------------------------------------------|----------------------------------|
| `list-idp-users`        | `GET /admin/realms/<realm>/users`                          | The page, as a list              |
| `get-idp-user`          | `GET /admin/realms/<realm>/users/<id>`                     | One account                      |
| `update-idp-user`       | `PUT /admin/realms/<realm>/users/<id>`                     | `{id}`                           |
| `delete-idp-user`       | `DELETE /admin/realms/<realm>/users/<id>`                  | `{id}`                           |
| `send-idp-user-actions` | `PUT .../users/<id>/execute-actions-email`                 | `{id}`                           |

**`user_id` is the Keycloak uuid, and not the email.** Read it from
`list-idp-users`, or from the `id` of the answer of `register-idp-user`. The
parameter is `user_id` and not `id` because `command-yuno` reserves `id` for
the yuno filter.

The value is validated before it is used, and not only read: it goes into the
path of the admin API, where a space breaks the request line and a `/` or a
`..` walks to another endpoint of the realm. Only the unreserved characters of
RFC 3986 are accepted, which is all a uuid needs, and `.` and `..` are refused:
they are made of those characters and they are a walk in the path
(`DELETE .../users/..` is `.../realms/R` to a server that normalizes it).
Anything else answers `invalid_user_id`. The `search` of `list-idp-users` is percent-encoded for the
same reason.

**`list-idp-users` pages, and the page is bounded.** `first` and `max` are the
Keycloak paging (default 50, ceiling 500), and `search` matches the username,
the first and last name and the email. The ceiling is there because the realm
is shared with every other product of the same organization: one call must not
be able to pull all of it. `brief=0` asks for the full representation.

**`update-idp-user` changes only what you pass.** `firstName`, `lastName`,
`enabled`, `emailVerified` and `requiredActions`. A field that you do not pass stays
as it is. These parameters, `brief` of `list-idp-users` and `actions` of
`send-idp-user-actions` are declared `DTP_JSON` (since SDK 7.27.0, before which they were
`DTP_STRING`, and the command parser now refuses a boolean or a list given to
a string): the handler reads each one in more than one shape. A boolean is
`true`/`false` from a SPA, or `1`/`0`, `true`, `yes` on the command line. A
list is a json list, the json of one, or one bare word. Send
`requiredActions=[]` to clear the pending actions of an account.

**`delete-idp-user` deletes in the IdP only.** The `treedb_authzs` record stays
where it is. The two planes are deleted one by one on purpose, so nobody loses
an authorization record to a cascade they did not ask for. Use `delete-user` of
the `authz` service for the other half.

**`send-idp-user-actions` is the invitation email again**, with the actions you
choose. The default is `UPDATE_PASSWORD`, and `VERIFY_EMAIL` is the other common
one. It needs the same `kc_email_client_id` and `kc_redirect_uri` as the
registration, and the realm needs SMTP. If Keycloak cannot send the email, the
answer is `-1` with the `error_code` `email_send_failed` (up to 7.44.5 it was
`kc_unavailable`, which said that Keycloak was down).

```bash
ycommand -c 'command-yuno id=<yuno> service=idp command=list-idp-users search=alice max=10'
ycommand -c 'command-yuno id=<yuno> service=idp command=update-idp-user user_id=<uuid> enabled=0'
ycommand -c 'command-yuno id=<yuno> service=idp command=send-idp-user-actions user_id=<uuid> actions=VERIFY_EMAIL'
```

### 7.5 The default role of a provisioned user

`C_AUTHZ` has the attr `default_role`, set in the config. When it reacts to
`EV_IDP_USER_CREATED` and the event carries no role, it links this one. Empty
is the default, and then the user enters and can do nothing, which is visible
and safe. A user that already has a record in the yuno does not get it, and
keeps its roles.

No role can be hardcoded, because the roles are defined in the `initial_load` of
each realm and none is guaranteed to exist. For the same reason the attr is
checked before it is used: a `default_role` that is not in `treedb_authzs`
creates the user with no role and logs an error, instead of failing in silence
for ever.

Set it in the yuno's config, where the trusted keys are too:

```json
{
    "global": {
        "Authz.default_role": "viewer"
    }
}
```

Up to 7.25.21 it was writable and persisted, and the way to set it was
`write-attr`. But `write-attr` is guarded only by the per-command gate, off by
default (§4.5): anyone who was able to send commands to the yuno was able to set it to
`root` and so give root to every user an IdP provisions. The same held for
`jwks`, where `write-attr` was able to plant a trusted signing key. Both are the
config's now. A value persisted by an older release is no longer read, and
the load says so once per start (*"Persistent attrs file holds an attr that
is not persistent: NOT loaded"*, with the attr's name) -- up to 7.25.22 it
was dropped in silence, and a node whose keys came only from `add-jwk` lost
its JWT logins at the restart with nothing in its log.

---

## 8. Sharp edges

### 8.1 `client_secret` in cleartext in batches

The localhost batch shows `client_secret: ""` (empty). A batch config is
cleartext JSON, and there is no encrypted-secret-store integration today, so
a real secret written into a batch is readable by anyone who reads the file.
Keep the secret out of every batch you commit: commit it blank and supply the
real value only on the node. If a real secret reaches git, it stays in the
history forever — rotate it in Keycloak first.

### 8.2 SMTP password in cleartext

`stress/c/listen/deploy-yuno/emailsender.artgins.json:7` has an SMTP
password field in cleartext JSON, and the example carries a placeholder. The
rule is the same as for `client_secret` (§8.1): a committed batch carries the
password blank, and the real value is set only on the node. There is no
environment-variable or secret-store path for it yet. Once loaded, the
password is also stored in the agent's treedb, in clear, with the rest of
the configuration.

### 8.3 The command authz check is OFF by default

[`command_parser.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/command_parser.c). The most important thing in this document.
The check is re-armed (§4.5) but **gated behind `enable_command_authz`, default
OFF**. By default the framework therefore **does not call**
`gobj_user_has_authz` for commands, and every authenticated user can run every
command. The effective posture is the same as the old commented-out state.
Plan for this:

  - On a stock yuno, do not use `pm_*` or `SDF_AUTHZ_X` for security. The gate
  is off.
- To enable the gate you need a running `C_AUTHZ` role model in that yuno.
  The global checker is **fail-closed**, so the gate without a role model
  denies all `SDF_AUTHZ_X` commands. Test it on staging first.
- For commands that **must** be gated on a yuno with no role model, call
  `gobj_user_has_authz` explicitly at the top of the handler instead.

### 8.4 Inject authz is unenforced; subscription authz is OFF by default

`EVF_AUTHZ_INJECT` ([`gobj.h`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.h)) is declared and the
global authz `__inject_event__` is registered ([`gobj.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.c)), but
no check runs when a peer injects an event: it has **no gate and no
enforcement** — declared only.

`EVF_AUTHZ_SUBSCRIBE` is enforced since 7.25.5 (§4.6), but behind
`enable_subscription_authz`, which is **off by default**. On a stock yuno any
authenticated user can therefore subscribe to any public event, the
`EV_TREEDB_NODE_*` feed of a treedb included.

### 8.5 Authz default is allow

`gobj_user_has_authz` returns `TRUE` if no checker is installed
([`gobj.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.c)). A yuno that did not register `C_AUTHZ` has zero
authz enforcement, even for the custom `gobj_user_has_authz` calls
inside individual gclasses. The default is open.

### 8.6 The `yuneta` bypass is authentication-only, and by address

[`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c) permits the `yuneta` user to authenticate without
JWT/password. It does **not** give `yuneta` automatic authz over
everything. The user must still own roles. In practice the agent's
`yuneta` user owns every role in production, but a fresh deployment
can authenticate as `yuneta` and still hit "no permission" on a
custom-gated operation.

What lets `yuneta` in is the **address** of the peer, `127.0.0.*` or one of
`allowed_ips`, and nothing else ([§4.2](#yuno-auth-login-by-address)). Two
cases make that address a lie:

- **A proxy on the same host** (nginx in front of a `C_IEVENT_SRV`): every
  client of the proxy connects from `127.0.0.1`, and is `yuneta`, root, with
  an empty `jwt`. Set `"Authz.trust_peer_ip": false` in that yuno (after
  7.30.14), or `proxy_bind 127.0.1.1;` in every proxied `location` on an older
  SDK.
- **`allow_anonymous_in_localhost` true**: a local peer names any user,
  administrators included, with no password.

Checklist for a yuno that an nginx of its own host serves:

```bash
grep -rn 'proxy_pass https\?://127\.0\.0\.' /etc/nginx/       # what nginx proxies locally
ycommand -c 'command-yuno id=<id> service=__yuno__ command=view-config' | grep -i 'trust_peer_ip\|allow_anonymous'
```

Each yuno that the first line names must show `trust_peer_ip` false in the
second, and none `allow_anonymous_in_localhost` true.

### 8.7 Legacy `idp_url` + `realm` still works

The deprecation warning is logged but the BFF accepts the legacy shape
and constructs the URL automatically ([`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)). Do not depend
on this. Migrate the batches.

### 8.8 HTTP_CL chain leak on rapid disconnect

[`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c). During load testing with aggressive
client disconnects in the middle of `/token`, the outbound HTTP client chain
is not always released. Watch the open-fd count of the process when the load
is unusual.

### 8.9 No real-IdP smoke tests

`tests/c/c_auth_bff/` runs against [`c_mock_keycloak.c`](https://github.com/artgins/yunetas/blob/7.48.0/tests/c/c_auth_bff/c_mock_keycloak.c). Regressions
against a real Keycloak release go unnoticed in CI. Manual smoke test
on staging is mandatory before any auth_bff release.

### 8.10 `cert_sync_copy_cmd` requires NOPASSWD sudo

`sudo -n /yuneta/store/certs/copy-certs.sh`. Pick the **smallest
possible NOPASSWD scope** — ideally only that exact script path. A
careless `yuneta ALL=(ALL) NOPASSWD: ALL` line in sudoers turns the
yuno process into a full-root foothold. Cert-sync needs nothing more
than the one script.

### 8.11 Cert-sync is host-global

The `cert_sync_*` attrs are on the agent, not on the realm. One host
shares one cert directory and one copy command across every realm.
If two realms need disjoint certs you cannot achieve it through
cert-sync — partition by host or ship cert paths directly via per-yuno
config.

### 8.12 Cookie Domain is shared across all yunos on the host

A cookie is not scoped by port: with or without `Domain` (§2.4), a cookie set
by the BFF on :1801 goes automatically to the WebSocket on :1800, on :1600 and
on the other ports of the same hostname. With `cookie_domain` set, and a `Host`
of that domain, the cookie goes to its subdomains too. This is deliberate, because it lets the SPA move
between services. But it means that any yuno on the same hostname can read the
cookie. Do not run an untrusted yuno on the same hostname as the BFF.
A PAGE of a sibling subdomain does not get a session with it: the gate takes
the cookie only from an allowed `Origin` (§3.1). A page served from another
port of the gate's own host name does, unless `allowed_origins` is set.

### 8.13 `reload-certs` is broadcast unconditionally

Every running yuno receives the event. A yuno without TLS does nothing in the
handler. If the `reload-certs` handler of a yuno has a bug, the cert change
produces a noisy error in every log, but the cert still propagates. The
broadcast is best-effort, not transactional.

---

## 9. Recipes

### 9.1 Configure auth_bff for a new project (with Keycloak)

```bash
# 1. realm + client in Keycloak first
#    - realm name: <project>
#    - client: Direct Access Grants On (/auth/login uses grant_type=password;
#      without it every login is refused)
#    - only if /auth/callback is used: Standard Flow + PKCE S256,
#      valid redirect uri = https://<project>.example/auth/callback

# 2. write the batch config
cat > /yuneta/development/yunetas/yunos/c/auth_bff/batches/<host>/auth_bff.1801.json <<'EOF'
{
    "issuer":               "https://auth.<project>.example/realms/<project>/",
    "client_id":            "<project>-spa",
    "client_secret":        "",
    "cookie_domain":        "<project>.example",
    "allowed_redirect_uri": "https://<project>.example/auth/callback"
}
EOF

# 3. cert in /yuneta/store/certs/ (provisioned by your copy-certs.sh)

# 4. install + create + run via the agent (see YUNO_LIFECYCLE.md §6.1)
```

### 9.2 Migrate a legacy `idp_url` + `realm` batch to `issuer`

```diff
- "idp_url":  "https://auth.example.com",
- "realm":    "yunetas.com",
+ "issuer":   "https://auth.example.com/realms/yunetas.com/",
```

That is all. The deprecation warning stops on the next start.
Verify the issuer URL with curl against
`<issuer>.well-known/openid-configuration`.

### 9.3 Add a user via `C_AUTHZ` commands

```bash
# create (the role parameter has the format roles^<role_id>^users)
ycommand -c 'command-yuno id=<yuno> service=authz command=create-user username=alice@example.com role=roles^operator^users'

# password: for an MQTT device only. A human account authenticates by JWT.
ycommand -c 'command-yuno id=<yuno> service=authz command=set-user-pwd username=alice@example.com password=<...>'

# inspect
ycommand -c 'command-yuno id=<yuno> service=authz command=users'
ycommand -c 'command-yuno id=<yuno> service=authz command=user-roles username=alice@example.com'
ycommand -c 'command-yuno id=<yuno> service=authz command=user-authzs username=alice@example.com'

# disable, or delete (force=1 also deletes a user that holds roles)
ycommand -c 'command-yuno id=<yuno> service=authz command=disable-user username=alice@example.com'
ycommand -c 'command-yuno id=<yuno> service=authz command=delete-user username=alice@example.com force=1'
```

There is no `add-user-role` command. `create-user` and `update-user` carry the
role in their `role` parameter. `create-user` refuses a user that exists, and it
makes a local account only. To
create the account in Keycloak and in the local treedb with one call, use
`register-idp-user` (§7.3).

**`update-user` with a `role` replaces all the roles of the user.** The user
keeps only the role of the command. To add one role and keep the others, link
the user to the role in the treedb of the users:

```bash
# add a role: the user keeps the ones it has
ycommand -c 'command-yuno id=<yuno> service=treedb_authzs command=link-nodes parent_ref=roles^operator^users child_ref=users^alice@example.com'

# take one role away
ycommand -c 'command-yuno id=<yuno> service=treedb_authzs command=unlink-nodes parent_ref=roles^operator^users child_ref=users^alice@example.com'

# read the roles before and after
ycommand -c 'command-yuno id=<yuno> service=authz command=user-roles username=alice@example.com'
```

For the agent itself, the service goes in the option of `ycommand`:
`ycommand --yuno_service=treedb_authzs -c 'link-nodes ...'`.

`delete-user` and `disable-user` close the open sessions of the user. A change of
roles does not, but the next command of an open session is checked against the new
roles. A user of `Authz.initial_load` is never deleted, also with `force=1`. Use
`disable-user` for that user (§4.2).

The `credentials` field of a user is **hidden** in the topic schema. A normal
read answers `null` for it, and that is the filter, not an empty password.

**So never write back what a plain read answered.** The `null` of a hidden
column in a view is a MASK, and written back it is a value: the stored
password is replaced by it. `disable-user`, `enable-user` and
`set-max-sessions` did exactly that until 7.25.4 -- they read the user,
changed one field, and updated the whole view -- so disabling, re-enabling or
bounding the sessions of a user ERASED its local password. They write only the
column they change now, and so must any code that changes a user:

```c
/*  the column that changes, nothing else  */
json_decref(gobj_update_node(treedb_authzs, "users",
    json_pack("{s:s, s:b}", "id", username, "disabled", 1), 0, gobj));
```

To read the password itself (as `check-user-pwd` does), ask for the hidden
columns: `json_pack("{s:b}", "show_hidden", 1)` as the options of
`gobj_get_node()`.

That is for C code of the yuno. Through a command of `treedb_authzs`, `read`
never answers a hidden column: `show_hidden` in the `options` asks `update`
(the permission of `set-user-pwd` and `check-user-pwd`), a `filter` on a
hidden column is refused to everybody, and `snap-content` and `print-tranger`
answer `null` for it. Up to 7.33.0 the option was not asked, and `read` read
the credentials of every user.

```bash
# with `read` only: -403 "No permission to 'update' in service 'treedb_authzs': the option 'show_hidden' asks for it"
ycommand -c 'command-yuno id=<yuno> service=treedb_authzs command=nodes topic_name=users options={"show_hidden":true}'

# anybody: -1 "<role^name>: The filter reads a hidden column of topic 'users_accesses': 'jwt_payload'"
ycommand -c 'command-yuno id=<yuno> service=authz command=accesses filter={"jwt_payload":{"email":"alice@example.com"}}'
```

The store of the users has a second door, `tranger_authz`, the `C_TRANGER`
of the same records. It answers the hidden columns as `null` too, to
everybody: in the records of `open-list`, `get-list-data` and `get-page`, in
the feed of `open-rt` (`EV_TRANGER_RECORD_ADDED`), and in the nodes
`print-tranger` shows. Up to 7.33.0 it knew no column, and `read` THERE -- or
on service `*` -- read the records whole.

```bash
# every record of `users`, with "credentials": null
ycommand -c 'command-yuno id=<yuno> service=tranger_authz command=open-list list_id=x topic_name=users return_data=1'
```

### 9.4 Add a role with limited authzs

`C_AUTHZ` has no create-role command. A role is a node of the `roles` topic of
the `authzs` treedb (§4.1). There are two ways to create one.

At each start, the service reads its `initial_load` attr, and makes the records that
are missing. It never changes a record that exists: if you edit the permissions of a
role there, a yuno that already has the role keeps the old ones.

```json
"initial_load": {
    "roles": [
        {"id": "root", "description": "Super-Owner of system", "realm_id": "*",
         "parent_role_id": "", "service": "*", "permission": "*", "disabled": false}
    ],
    "users": [
        {"id": "yuneta", "roles": ["roles^root^users"]}
    ]
}
```

At run time, the treedb service of the same yuno creates the node. The topic
requires `id`, `description`, `realm_id`, `service` and `permission`. The JSON
of `record` must have no spaces:

```bash
ycommand -c 'command-yuno id=<yuno> service=treedb_authzs command=create-node topic_name=roles record={"id":"read_only","description":"Read-only","realm_id":"*","service":"__yuno__","permission":"__read_attribute__"}'
ycommand -c 'command-yuno id=<yuno> service=authz command=roles'
```

Remember §8.3 — role assignments restrict command execution only on a yuno that
has `enable_command_authz` set (and a running `C_AUTHZ` role model). With the
gate off (default) the roles exist but are not consulted at the command
boundary.

### 9.4b Turn the command authz gate ON for a yuno

```bash
# Set it in the yuno's config (SDF_RD — cannot be flipped via write-attr).
# Effective config = main.c fixed/variable_config merged with external JSON;
# add to the external batch JSON or main.c variable_config:
#   "enable_command_authz": true
#
# Pre-flight: the yuno MUST run a C_AUTHZ role model, else the fail-closed
# global checker denies every SDF_AUTHZ_X command. Verify first:
ycommand -c 'command-yuno id=<yuno> service=__yuno__ command=view-config' | grep -i enable_command_authz
ycommand -c 'command-yuno id=<yuno> service=authz command=user-authzs user_id=<me>'

# Then restart the yuno so the new config is read, and smoke-test a gated
# command as a low-privilege user (expect -403) and as an authorized one.
```

### 9.5 Rotate TLS certs

Typical letsencrypt flow:

```bash
# 1. let certbot renew (cron / systemd timer on the host)
sudo certbot renew --quiet

# 2. cert_sync runs on the agent's next tick (default 15 min);
#    to force it sooner:
ycommand -c 'cert-sync-now'

# 3. inspect
ycommand -c 'cert-sync-status'
# expect:
#   last_action: <recent timestamp>
#   last_result: ok
#   failures:    0

# 4. confirm yunos are using the new cert
openssl s_client -connect <host>:<port> -showcerts </dev/null 2>/dev/null \
    | openssl x509 -noout -dates
```

### 9.6 Diagnose "no permission" failures

With the command gate **off** (default), "no permission" only fires from
explicit `gobj_user_has_authz` calls inside specific gclasses, for example the
self-management commands of `C_AUTHZ`. With `enable_command_authz` **on**, the
dispatcher itself can also answer `-403 No permission to execute command`.
Read `enable_command_authz` of the yuno first, to know which path denied you.

```bash
# 1. who am I, according to the yuno?
ycommand -c 'command-yuno id=<yuno> service=__yuno__ command=view-attrs name=__username__'

# 2. what does the authz service say my authzs are?
ycommand -c 'command-yuno id=<yuno> service=authz command=user-authzs user_id=<me>'

# 3. enable the authzs trace globally to see the predicate's verdict
ycommand -c 'command-yuno id=<yuno> service=__yuno__ command=set-global-trace level=authzs set=1'
tail -F /yuneta/realms/*/*/*^<yuno>/logs/*.log | grep -a '"msg":' | grep -i authz
ycommand -c 'command-yuno id=<yuno> service=__yuno__ command=set-global-trace level=authzs set=0'
```

If the trace shows the predicate returning `TRUE` but the operation
still rejects, the rejection is from a different gate (cookie domain
mismatch, JWT expiry, account `disabled=true`). Look at the BFF and
`C_AUTHZ` logs.

### 9.7 Provision the Keycloak admin client for `register-idp-user`

Read §7.3 first. This recipe creates the confidential client, gives it the
`manage-users` role, and configures the `idp` service. Before you start,
configure SMTP
in the realm (Realm settings → Email). Without SMTP the invitation email never
leaves Keycloak.

**1. Create the client, and read its secret.** Run this from a shell with
`curl` and `python3`:

```bash
KC=https://auth.example.com
REALM=<realm>
CLIENT=user-provisioner-<consumer>

read -r -s -p "Keycloak admin password: " KCPASS; echo
TOKEN=$(curl -s -X POST "$KC/realms/master/protocol/openid-connect/token" \
    -d grant_type=password -d client_id=admin-cli -d username=<admin-user> \
    --data-urlencode "password=$KCPASS" \
    | python3 -c 'import sys,json;print(json.load(sys.stdin)["access_token"])')

#   The client: confidential, with a service account, and no browser flow.
curl -s -X POST "$KC/admin/realms/$REALM/clients" \
    -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
    -d "{\"clientId\":\"$CLIENT\",
         \"description\":\"C_IDP_KEYCLOAK register-idp-user\",
         \"publicClient\":false,
         \"serviceAccountsEnabled\":true,
         \"standardFlowEnabled\":false,
         \"directAccessGrantsEnabled\":false}"

#   The manage-users role of realm-management, on its service account.
get_id() { python3 -c 'import sys,json;d=json.load(sys.stdin);print(d[0]["id"] if isinstance(d,list) else d["id"])'; }
CID=$(curl -s -H "Authorization: Bearer $TOKEN" "$KC/admin/realms/$REALM/clients?clientId=$CLIENT" | get_id)
SA=$(curl -s -H "Authorization: Bearer $TOKEN" "$KC/admin/realms/$REALM/clients/$CID/service-account-user" | get_id)
RM=$(curl -s -H "Authorization: Bearer $TOKEN" "$KC/admin/realms/$REALM/clients?clientId=realm-management" | get_id)
ROLE=$(curl -s -H "Authorization: Bearer $TOKEN" "$KC/admin/realms/$REALM/clients/$RM/roles/manage-users")
curl -s -X POST "$KC/admin/realms/$REALM/users/$SA/role-mappings/clients/$RM" \
    -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' -d "[$ROLE]"

#   The secret.
curl -s -H "Authorization: Bearer $TOKEN" "$KC/admin/realms/$REALM/clients/$CID/client-secret"
```

CAUTION: If one of these commands prints nothing, do it again with `-i` and
without `-s`. A failed `curl` inside a pipe does not stop the shell, and the
next command reads zero bytes. Then the message that you read is a Python
error, and not the answer of Keycloak.

**2. Configure the `idp` service of the yuno.**

CAUTION: The secret travels on the command line. After the command, clear the
history of the shell.

```bash
ycommand -c 'command-yuno id=<yuno> service=idp command=set-kc-config kc_base_url=https://auth.example.com kc_realm=<realm> kc_admin_client_id=user-provisioner-<consumer> kc_admin_client_secret=<secret> kc_email_client_id=<spa-client> kc_redirect_uri=https://<spa-host>/'
```

**3. Do a test.**

```bash
ycommand -c 'command-yuno id=<yuno> service=idp command=view-kc-config'
ycommand -c 'command-yuno id=<yuno> service=idp command=register-idp-user email=alice@example.com'
```

A good registration answers `User registered: alice@example.com`, plus the
Keycloak `id` of the account. If the answer carries an `error_code` or a
`warning`, read the two tables of §7.3.

---

## 10. Code pointers

| What                                              | Where                                                                  |
|---------------------------------------------------|------------------------------------------------------------------------|
| `C_IDP_KEYCLOAK` gclass                           | [`kernel/c/root-linux/src/c_idp_keycloak.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_idp_keycloak.c)                             |
| `C_AUTH_BFF` gclass                               | [`kernel/c/root-linux/src/c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)                                 |
| auth_bff yuno wrapper                             | [`yunos/c/auth_bff/src/c_auth_bff_yuno.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/auth_bff/src/c_auth_bff_yuno.c)                               |
| auth_bff endpoints dispatcher                     | [`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)                                               |
| auth_bff attrs (`issuer`, deprecated `idp_url`)   | [`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)                                                 |
| PKCE token call                                   | [`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)                                               |
| Cookie builder                                    | [`c_auth_bff.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_auth_bff.c)                                                 |
| libjwt entry point                                | [`kernel/c/libjwt/src/jwt-verify.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/libjwt/src/jwt-verify.c)                                  |
| `C_AUTHZ` gclass                                  | [`kernel/c/root-linux/src/c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c)                                    |
| `authzs` treedb schema                            | [`kernel/c/root-linux/src/treedb_schema_authzs.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/treedb_schema_authzs.c)                |
| `register-idp-user` + the three Keycloak calls    | [`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c) (`kc_get_token`, `kc_create_user`, `kc_send_email`) |
| `kc_*` attrs, `set-kc-config` / `view-kc-config`  | [`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c)                                                    |
| Role inheritance walk                             | [`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c) (`get_user_roles`)                               |
| `yuneta` super-user bypass                        | [`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c)                                                    |
| `__username__` write-side                         | [`c_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_authz.c)                                             |
| `gobj_user_has_authz`                             | [`gobj.h`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.h), [`gobj.c:9400`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.c#L9400)                                 |
| `SDATAPM` / `SDATAAUTHZ` macros                   | [`gobj.h`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.h)                                                       |
| Command authz check (gated opt-in)                | [`kernel/c/gobj-c/src/command_parser.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/command_parser.c)                          |
| `enable_command_authz` attr (`c_yuno`)            | [`kernel/c/root-linux/src/c_yuno.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_yuno.c)                              |
| Command authz regression test                     | [`tests/c/command_authz/test_command_authz.c`](https://github.com/artgins/yunetas/blob/7.48.0/tests/c/command_authz/test_command_authz.c) |
| `EVF_AUTHZ_*` flags                               | [`gobj.h`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.h)                                                       |
| Agent's cert_sync attrs                           | [`yunos/c/yuno_agent/src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c)                             |
| [`cert_sync_tick`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c#L26364) (diff + broadcast)               | [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c)                                                  |
| `cert_sync_broadcast_reload`                      | [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c)                                                  |
| `cert-sync-now` / `cert-sync-status` commands     | [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.0/yunos/c/yuno_agent/src/c_agent.c)                                                  |
| `reload-certs` handler in TCP server              | [`kernel/c/root-linux/src/c_tcp_s.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/root-linux/src/c_tcp_s.c)                            |
| Per-yuno cert paths (example)                     | `yunos/c/auth_bff/batches/localhost/auth_bff.1801.json:26-27`          |
| Localhost dev OIDC batch                          | `batches/localhost/auth_bff.1801.json:55-58`                           |
