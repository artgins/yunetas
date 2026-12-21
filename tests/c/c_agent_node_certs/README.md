# c_agent_node_certs test

Tests the certificates of the node, on the agent's own source
(`yunos/c/yuno_agent/src/node_certs.c`, compiled into the test). The agent
uses it for the command `info-certs` (7.34.47+).

## What it pins

1. `certs_of_dir()` gives one row for each `*.crt` file of a directory,
   sorted by name. It skips a directory named `*.crt`, a hidden file, a
   backup such as `valid.crt.replaced-<date>`, and the other files.
2. The status of each certificate: `valid`, `expiring` (5 days left, with
   `warn_days` 21), `expired`, `not-yet-valid` (only when the `openssl` of
   the machine is 3.2 or later), `invalid` (a text file) and `unreadable`
   (mode 000, skipped as root). The key of each: `match`, `mismatch`,
   `none` and `unreadable` (an encrypted key). The chain.
3. The fields of a certificate that is read: the cn, `certs_in_file` 2 for
   a fullchain, `self_signed`, `days_remaining`, `expires` as the UTC date
   of `not_after`, and the paths of the certificate, its key and its chain.
   ytls logs the two WARNINGs: the file that holds no certificate, and
   the encrypted key. With `warn_days` 0, a certificate of 5 days is
   `valid`.
4. A directory of the agent's kind (the key beside the certificate): its
   self-signed pair with `key` `match`, and a trusted CA with `key` `none`.
   `add_cert_users()` names a user once, when a string of its
   configuration, at any depth, is the path of the certificate, of its key
   or of its chain.
5. A directory that is not there gives `NULL` and its reason, and nothing is
   logged: the caller says it.
6. `add_missing_certs()` adds one row with status `missing` for a `*.crt` of
   the top of the store that a configuration names and that is not there.
   Each user is in its `used_by` once. A key, a file of a subdirectory, a
   file of another directory and a certificate that is there get no row.

## Run

```bash
ctest -R test_c_agent_node_certs --output-on-failure --test-dir build
```
