/****************************************************************************
 *          c_auth_bff.h
 *          Auth_bff GClass — Backend For Frontend OAuth2 helper.
 *
 *  The BFF runs as a separate HTTP listener, on the port its yuno
 *  configures (there is no default port).
 *  It provides five POST endpoints consumed by the browser SPA, plus the
 *  CORS preflight (OPTIONS):
 *
 *    POST /auth/login     — password grant (Direct Access Grant) with the IdP
 *    POST /auth/callback  — exchange PKCE authorization code for tokens
 *    POST /auth/refresh   — refresh access_token using the httpOnly cookie
 *    POST /auth/logout    — revoke refresh_token and clear cookies (with
 *                           no refresh_token cookie, only clear them)
 *
 *  Every request that reads or changes the session is served only to the
 *  SPA's Origin: allowed_origin, or, with it unset, the BFF's own
 *  (https:// and the Host of the request, http:// too on a connection that
 *  is not TLS). See c_auth_bff.c.
 *    POST /auth/token     — return the access_token to JS (opt-in; off by
 *                           default; see `expose_access_token` in c_auth_bff.c)
 *
 *  Tokens are NEVER returned to JavaScript, with ONE opt-in exception:
 *  POST /auth/token (gated by the `expose_access_token` attr, default off)
 *  returns the access_token so a multi-backend SPA can forward it in a
 *  C_IEVENT_CLI identity_card to another backend host.  Everywhere else the
 *  tokens are written as httpOnly; Secure; SameSite=Strict cookies so the
 *  browser forwards them automatically with every WebSocket HTTP Upgrade to
 *  the backend yuno, on any port of the same host (a cookie is not scoped
 *  by port).
 *
 *  IdP configuration (priority order):
 *
 *    1. Explicit endpoints — set both `token_endpoint` and
 *       `end_session_endpoint` to the full URLs.  Skips discovery.
 *
 *    2. OIDC discovery — set `issuer` to the IdP issuer URL
 *       (e.g. https://auth.example.com/realms/foo/).  At mt_start the
 *       BFF GETs <issuer>/.well-known/openid-configuration and caches
 *       the resolved endpoints.  Standard OIDC, IdP-agnostic.
 *
 *    3. Failover — set `issuers` to two or more issuer URLs of the SAME
 *       realm (one served by each IdP), in order of preference.  A login
 *       goes to the first that answers; a refresh and a logout go to the
 *       IdP of their session.  See "Failover between IdPs" in
 *       c_auth_bff.c.
 *
 *  The `iss` claim of every JWT validated by c_authz must match the
 *  `issuer` value returned by the discovery document (or the issuer of
 *  the IdP backing the explicit endpoints) -- with `issuers`, c_authz
 *  must accept every one of them.
 *
 *  Copyright (c) 2026, ArtGins.
 *  All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gobj.h>

#ifdef __cplusplus
extern "C" {
#endif

/***************************************************************
 *      GClass name
 ***************************************************************/
GOBJ_DECLARE_GCLASS(C_AUTH_BFF);

/****************************************************************************
 *  BFF error response contract (browser-facing)
 *
 *  Every error response to the browser carries a JSON body of the shape:
 *
 *    { "success": false,
 *      "error_code": "<stable_snake_case_code>",
 *      "error":      "<english fallback, NOT for display>" }
 *
 *  The `error_code` is the stable contract with the GUI — use it as the
 *  i18n translation key.  The `error` field is a developer-facing English
 *  fallback, mirrored into the server logs; the GUI must NOT display it
 *  as-is (end users never want to read "IdP token exchange failed").
 *
 *  A logout served ends in the browser whatever failed: any of these
 *  answers to it carries both cookies cleared (server_busy too). The
 *  error tells the SPA that the session may still be open at the IdP.
 *
 *  ---------------------------------------------------------------------
 *  Codes emitted by the login/token path (after talking to IdP)
 *  ---------------------------------------------------------------------
 *  invalid_credentials       401  Wrong username or password (LOGIN only)
 *  session_expired           401  Refresh_token or auth code no longer
 *                                 valid — emitted for REFRESH and
 *                                 CALLBACK actions instead of
 *                                 invalid_credentials, because the user
 *                                 did not type anything wrong; their
 *                                 session simply timed out.
 *  account_disabled          403  Account disabled / not fully set up
 *  auth_rate_limited         429  Too many login attempts (the IdP's
 *                                 Retry-After passed on when it is
 *                                 delay-seconds of 1 to 10 digits or a
 *                                 real HTTP-date, as IMF-fixdate); also
 *                                 the BFF's own brake of /auth/login
 *                                 (max_login_failures), before talking
 *                                 to the IdP, with the seconds of its
 *                                 wait as Retry-After
 *  auth_service_unavailable  502  IdP unreachable or 5xx; also an IdP
 *                                 that closed the connection before
 *                                 answering (the request is not sent
 *                                 again)
 *  auth_config_error         500  BFF misconfigured (bad client_id, ...)
 *  auth_unexpected_error     502  IdP returned something unexpected
 *                                 (also a success with no access_token,
 *                                 with a token that is not a string or
 *                                 has a byte a cookie cannot carry, a
 *                                 body over 1 MB, headers over 64 KB, or
 *                                 an answer that breaks the protocol:
 *                                 logged as a WARNING, "IdP answer
 *                                 refused", data of a peer)
 *  auth_empty_response       502  IdP success whose body is not a JSON
 *                                 object (empty, not JSON, another JSON
 *                                 type): a WARNING, "IdP answer refused"
 *  auth_timeout              504  Watchdog fired, no reply in time
 *
 *  token_too_large           500  IdP token does not fit in a browser
 *                                 cookie: its name and value pass 4096
 *                                 bytes (BFF_COOKIE_MAX; an access_token
 *                                 over 4084 bytes, a refresh_token over
 *                                 4083); the `error` says the sizes
 *
 *  ---------------------------------------------------------------------
 *  Codes emitted by request validation (before talking to IdP)
 *  ---------------------------------------------------------------------
 *  method_not_allowed        405  Request was not POST
 *  missing_body              400  POST without JSON body
 *  missing_params            400  Required body fields absent
 *  redirect_uri_not_allowed  400  redirect_uri not allowed by
 *                                 allowed_redirect_uri (exactly it, or
 *                                 a path under it ending in "/", which
 *                                 no server reads out of it)
 *  origin_not_allowed        403  The Origin of /auth/login, callback,
 *                                 refresh, token, or a logout with a
 *                                 cookie, is not exactly allowed_origin;
 *                                 with allowed_origin unset, not
 *                                 https:// and the Host of the request,
 *                                 nor http:// and it on a connection
 *                                 that is not TLS (/auth/token: always
 *                                 refused then);
 *                                 the error names the Origin received
 *                                 and the one allowed
 *  missing_refresh_token     401  /auth/refresh called without RT cookie
 *                                 (/auth/logout without it answers
 *                                 success)
 *  token_too_large           400  /auth/refresh or /auth/logout with a
 *                                 refresh_token cookie, /auth/token with
 *                                 an access_token cookie, whose name and
 *                                 value pass 4096 bytes (not one the BFF
 *                                 wrote)
 *  missing_access_token      401  /auth/token called without AT cookie
 *                                 (only reachable when expose_access_token=true)
 *  unknown_endpoint          404  URL not one of /auth/{callback,login,refresh,
 *                                 logout,token}; also /auth/token when
 *                                 expose_access_token is false (invisible)
 *  server_busy               503  Pending queue full
 *  internal_error            500  /auth/token could not build its reply
 *                                 (the access_token cookie is not valid
 *                                 UTF-8, or out of memory); also an error
 *                                 answered without its code (a bug of the
 *                                 BFF, logged with a stack)
 *
 *  New codes MUST be added here first, then implemented in c_auth_bff.c,
 *  then added to the GUI i18n catalogue.  Never introduce an error_code
 *  that is not listed in this header.
 ****************************************************************************/

/****************************************************************************
 *              Prototypes
 ****************************************************************************/
PUBLIC int register_c_auth_bff(void);

#ifdef __cplusplus
}
#endif
