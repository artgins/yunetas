---
name: yuneta-sdk-user
description: "For a session that develops an application on the Yuneta SDK (the deploy center, or an application with its own yunos and GUI): what it can do with the SDK, where to look first, how to report a defect or ask for something that is missing, and what to do with each release. Load it when something of the SDK fails, is missing or gets in your way."
---

# Use the SDK from an application

The SDK is read-only for you. Its owner is Yuneta Dev. Load `yuneta-team` too.

You can read all the code of the SDK, compile against it, and run its tools.
You do not edit it, and you do not commit in it or in its submodules. A local
patch is lost with the next update, and nobody else has it.

## Look here first

1. The docs of the SDK, in `docs/doc.yuneta.io/` and at
   <https://doc.yuneta.io>.
2. `CLAUDE.md` of the SDK, section *C API footguns*. Many strange failures are
   there.
3. `TODO.md` and `DECISIONS.md` of the SDK. The defect can be known, or it is
   a limit that stays, with its reason.
4. `CHANGELOG.md`. The correction can be in a later version than yours.

Make sure of the version that you use before you report. In a node with the
package, a binary says it with `--version`. In a node with the source, the
file `YUNETA_VERSION` says it.

## Know what changed in another yuno

Do not ask again and again with a timer: subscribe. Three rules cover almost all:

- A service subscribes to a service. A view or a child gobj is not one.
- Put `__service__` (who publishes) and `__filter__` (what you want) in the `kw`.
- Subscribe first, and then ask for the state with a command. Do it again when the
  link opens.

`docs/doc.yuneta.io/guide/guide_subscriptions.md` has the public events of each
yuno of the SDK, the examples in C and in JavaScript, and how to see the
subscriptions of a yuno that runs. If the event that you need does not exist, ask
for it as below.

## Report a defect

Find the real error first. A yuno writes it in its log, and `--verbose` shows
it in a tool. Then send one message for each defect:

```text
Defect in the SDK: C_EXAMPLE does not connect again after a TLS error.
Version: 7.44.5, Debian 13, package.
What I did: the peer changed its certificate while the link was open.
What I expected: a new connection in some seconds.
What happened: no more tries. Log: "TLS handshake FAILS", then nothing.
How to see it again: 1) ... 2) ... 3) ...
How much it hurts: the gate stays down until a restart.
```

If you do not know the cause, say so. A wrong cause costs more time than none.

Do not hide the defect in your application. If you cannot wait, write the
smallest workaround in your own repository. Put next to it a comment with the
defect and the version, so that you can remove it later.

## Ask for something that is missing

Say the need and not the solution: what your application has to do, how many
times, with how much data, and what you do today in its place. Yuneta Dev
knows if the SDK can already do it in another way.

The kernel is in its last phase. A new function enters only when the user
chooses it. So say which of these two it is:

- `blocks`: the application cannot do its work without it.
- `helps`: there is another way, and it is worse. Say which one.

## With each full release

1. Read the section of the version in `CHANGELOG.md`, first what changes the
   behavior and what is removed.
2. Compile all your yunos and your GUI from a clean build.
3. Run your tests.
4. Tell Yuneta Dev what failed, with the exact error. If nothing failed, say
   that, with the version.
