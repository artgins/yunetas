# authz_accepted_clients test

Tests which clients of the identity provider log in to a yuno
(`kernel/c/root-linux/src/c_authz.c`, attribute `accepted_clients`).

The client of a login token is its `azp`. With a list, a token opens a session
only if its `azp` is in the list. With no list, any client of an issuer of
`jwks` logs in.

One yuno holds a real `C_AUTHZ` (store under
`/tmp/test_authz_accepted_clients_store`). Its `jwks` has one HS256 key of the
issuer `https://idp.test.example/realms/test`. Its users are alice and bob
(`@example.com`). The driver signs the tokens, and logs in with
`gobj_authenticate()` from a peer of its own.

`test_authz_accepted_clients` (`accepted_clients` `["app-one", "app-three"]`):

1. alice by app-one: a session.
2. alice by app-two: refused, *"The token is of a client not accepted here"*,
   ONE warning that names app-two.
3. alice by app-two, with app-one in the `aud`: refused the same.
4. alice with no `azp`: refused, *"The token does not say its client (azp)"*,
   ONE warning.
5. alice with a number as `azp`: refused as with no `azp`.
6. bob by app-three: a session.
7. the local method `verify_jwt` with no audience, alice by app-two: refused,
   no log.
8. `verify_jwt`, alice by app-one: good.

`test_authz_accepted_clients_any` (no list, the default): the same eight, all
good, no warning.

`test_authz_accepted_clients_text` (`accepted_clients` `"app-one"`, a text): it
is a list of one. Bob by app-three is refused too.

`test_authz_accepted_clients_wrong` (`accepted_clients` is a dict): one ERROR at
the start, *"accepted_clients is not a list of clients: no login token opens a
session"*. The eight are refused, *"The accepted clients are not well configured
here"*. Up to 7.44.5 a text and a dict were an empty list, and any client logged
in.

In all, no log line carries a token of the test, and no memory is left.

```bash
ctest -R authz_accepted_clients --output-on-failure --test-dir build
```
