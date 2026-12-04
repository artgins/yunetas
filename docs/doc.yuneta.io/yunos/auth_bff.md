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
| `browser_timeout_request` | `10000` ms | A request that does not arrive whole gets `408 Request Timeout`; a connection that sends none is closed |
| `browser_timeout_inactivity` | `75` s | A connection with nothing received is closed |

```json
"gclass": "C_AUTH_BFF",
"kw": {
    "browser_max_body_size": 16384,
    "browser_timeout_request": 10000,
    "browser_timeout_inactivity": 75
}
```

## Commands

| Command | Description |
|---------|-------------|
| `view-bff-status` | Snapshot of every `C_AUTH_BFF` instance: queues, pending tasks, active IdP round-trip |
| `help` | Command help |

## Deep dive

See [Auth, permissions, TLS](../../../yunos/c/yuno_agent/YUNO_AUTH.md) for the
full OIDC / `auth_bff` flow, [`C_AUTHZ`](#gclass-c-authz), the cookie model and cert-sync.
