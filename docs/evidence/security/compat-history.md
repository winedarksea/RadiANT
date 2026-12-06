# Compat security (section 11): status notes and fix records

Checked by: nothing — treat as narrative. This is a record of the dated status
notes and fix records that
[`../../radiant-security-compat.md`](../../radiant-security-compat.md) used to
carry inline, moved here verbatim when the reference was rewritten to state
current behaviour. Section references inside the passages are to the security
specification as it stood then, when section 11 was part of
`docs/radiant-security.md`.

## 11.4 Tier II: the owed tag

…clock. Before this, 17 of 998 windows were lost with no packet lost
  (TODO security item 12, fixed 2026-11-08).

## 11.5 Layer C: implementation status

**Implementation status (2026-11-14): library only, no shipped caller.** Layer C
(the state machine below, the command path of §11.6 and its replay floor) is
implemented in `radiant/src/profiles/radiant_profile_private.c` and covered by
`radiant/tests/src/test_profile_private.c`, but no shipped image runs it.
Nothing outside the tests calls `radiant_profile_private_attach()` or
`radiant_profile_private_on_command()`. `apps/hrm_ble` links `radiant_profile_compat.c` but
never attaches a compat client (`radiant_profile_hr_set_compat()` is never called), and
no transmitting app lists `radiant_profile_private.c` in its sources. The bridge and
Matter builds of `apps/dongle_thread` turn on `CONFIG_RADIANT_PROFILES`, so
there the file is compiled into the radiant library but nothing references it,
and the linker's section garbage collection drops it. What this section and
§11.6 describe is the library's behaviour, not something a deployed node does
today.

## Review and decision tags removed from the reference

Each row is a rule the reference still states, with the review item or
decision that introduced it. The tag was dropped from the reference text.

| Section | Rule | Source |
|---|---|---|
| §11.6 | A replayed command inside its interval meets a per-operation floor | status note 2026-11-14 |
| §11.7 | Over-air enrolment has no nonce commit/reveal | section 7.4 amendment 2026-11-13 |
| §11.7 | The exchange delivers the root and never replaces it, so a won window opens past traffic | security review 2026-11-13, item 6; owner 2026-11-14 |
