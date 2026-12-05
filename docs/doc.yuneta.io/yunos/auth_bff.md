(yuno-auth_bff)=
# `auth_bff`

OAuth 2 / OpenID Connect **Backend-For-Frontend**. It mediates between browser
SPAs and an identity provider (Keycloak, Google, …) so the SPA never handles
raw tokens: they are kept server-side and the browser only gets an httpOnly
cookie. It offers two ways in: `/auth/login` (the password grant, from the
SPA's own form, which is what `gui_agent` and `gui_treedb` use) and `/auth/callback`
(the authorization-code flow with PKCE). The
[OAuth2 / BFF guide](../guide/guide_oauth2_pkce_bff.md) has the whole contract.

## Architecture

```
C_AUTH_BFF_YUNO (default service)
    __bff_side__ : gate of per-connection C_AUTH_BFF instances
```

The yuno (`C_AUTH_BFF_YUNO`) hosts a `__bff_side__` gate. Each client
connection gets its own [`C_AUTH_BFF`](#gclass-c-auth-bff) gobj that drives the OIDC round-trip with
the IdP. The protocol/flow details live in the **Auth, permissions, TLS**
chapter.

## Limits of the browser side

The port of the BFF is open to anybody, and each connection takes one channel
of the pool of its batch (`"__range__": 25`). [`C_AUTH_BFF`](#gclass-c-auth-bff)
bounds each connection with three attributes, which have defaults:

| Attribute | Default | Effect |
|-----------|---------|--------|
| `browser_max_body_size` | `16384` bytes | A longer body gets `413 Content Too Large` |
| `browser_timeout_request` | `10000` ms | A request that does not arrive whole gets `408 Request Timeout`. A connection that sends none is closed |
| `browser_timeout_inactivity` | `75` s | A connection with nothing received is closed |

```json
"gclass": "C_AUTH_BFF",
"kw": {
    "browser_max_body_size": 16384,
    "browser_timeout_request": 10000,
    "browser_timeout_inactivity": 75
}
```

## The brake of /auth/login

A login goes to the IdP from the address of the BFF, and by default the BFF
sends every login it gets. Both are opt-in attributes of
[`C_AUTH_BFF`](#gclass-c-auth-bff), in the `kw` of the batch:

| Attribute | Default | Effect |
|-----------|---------|--------|
| `max_login_failures` | `0` (no brake) | Logins of one user from one address that go to the IdP with no wait. After them, unless the IdP accepted one, the next waits `login_failure_wait` (1000 ms), then twice that, up to `login_failure_max_wait` (60000 ms). A login in a wait gets `429 auth_rate_limited` with `Retry-After`, the IdP not asked |
| `idp_forward_client_address` | `false` | The requests to the IdP carry `X-Forwarded-For` with the address of the browser |
| `client_address_header` | empty | Behind a proxy: the header in which the proxy writes the address of the browser. Read only from a peer of `trusted_proxies` (`["127.0.0.1", "::1"]`) |

```json
"gclass": "C_AUTH_BFF",
"kw": {
    "max_login_failures": 5,
    "idp_forward_client_address": true
}
```

Behind nginx on the same host every browser has the address `127.0.0.1`: add
`"client_address_header": "X-Real-IP"` and, in nginx,
`proxy_set_header X-Real-IP $remote_addr;`. Without it the brake counts all
the browsers as one.

## Commands

| Command | Description |
|---------|-------------|
| `view-bff-status` | Snapshot of every `C_AUTH_BFF` instance: queues, pending tasks, active IdP round-trip |
| `help` | Command help |

## Deep dive

See [Auth, permissions, TLS](../../../yunos/c/yuno_agent/YUNO_AUTH.md) for the
full OIDC / `auth_bff` flow, [`C_AUTHZ`](#gclass-c-authz), the cookie model and cert-sync.
