# Grant-bound live-host hold: safety slice, not Beta qualification

Parent: `5747003733146c38230b3b20e9be403d3f7faa24` (contains native runner `6b47fd7`).

The existing runner already owns its maintenance gate and retains the live child
handle, process creation identity and run-store fingerprint. Its diagnostic
`grant_epoch` argument was only a string; it did not establish a persisted grant.
The separate JS scoped server coordinator terminally closes its nine named
participants. Its browser result remains a remote ACK claim, not an in-process
browser receipt. Neither implementation excludes external writers.

## Implemented

`request_granted_private_live_drain` captures the exact persisted
`NativeShareStore::authorize` mapping and local grant token, then releases the
short-lived lock before starting asynchronous work. Its state retains the store
and immutable mapping. Every runner binding check (before and after receive,
before and now after send, final observation, and observed-state query) performs
a fresh locked authorization read and exact grant comparison. Revocation,
re-grant, lock contention and unreadable records fail closed. An implicit host
data root or a canonical path different from the authorized root is rejected.
The existing maintenance gate and live process remain held until explicit
terminal release; failed IPC closes the private channel, without reopening page
or service admission. No grant lock is held across IPC, so revoke is not blocked.

Three C++ tests cover actual persisted grant revoke during receive, revoke plus
re-grant after a claimed observation, and a mismatched/absent explicit root.
Tests are added but not yet compiled/run: this cloud environment has no Qt6.
Existing diagnostic string-only entry remains explicitly diagnostic for current
Android/Windows probes; it is not a production authorization entry.

## Remaining, deliberately not claimed

- This entry is not wired into NativeSession production source issuance.
- No transferable or authoritative full-state proof is created.
- Browser lifetime custody and all generation/storage/writer coverage remain
  incomplete; a network ACK is still only an at-send observation.
- No external-writer exclusion, durable snapshot unknown-result recovery, actual
  VSS capture, complete Android handoff, or production publication is enabled.
- Authorization checks are boundary checks, not a continuous revoke monitor or
  an atomic publication permit. NativeSession's existing per-enqueue lock is
  still required at publication. No observation extends the fixed deadline.
- Canonical path matching binds the grant's intended scope; it is not pinned
  filesystem identity or protection against replacement/reparse races. The
  source capture path must independently enforce pinned-handle checks.
- A production-owned job capability/RAII session and a verified finalization
  path remain necessary. This change must not be presented as that completion.

## Session-owned RAII continuation

The preceding grant slice was subsequently strictly compiled on Windows and its
seven runner tests passed (parent's verified report). The continuation adds
`ManagedLiveSourceHold` in the actual desktop runtime, not the test namespace.
It reserves the real `TaskController`, owns the runner maintenance token, monitors
cancellation and observed-state invalidation, and retains the reservation through
an in-flight worker even if its C++ owner is destroyed. Cleanup closes the private
channel only after worker handle ownership returns; it does not stop an unrelated
process or reopen frozen services.

`NativeSession::begin_bootstrap_live_hold` now owns this RAII object and binds it
to the connected authenticated peer. Cancellation/disconnect/session destruction
terminates the hold. An attached live hold cannot silently fall back to the old
stopped-source path. Preparation, context validation and publication gates invoke
the explicit deny-until-qualified check. Existing per-enqueue authorization locks
remain untouched; the new deny gate never reacquires those locks.

Three additional lifecycle-double tests cover exclusive task ownership, owner
destruction while a worker is outstanding, and task cancellation. They do not
replace Windows compilation, actual IPC, browser proof or production handoff.
This continuation still requires compilation/testing. UI invocation and eventual
qualified snapshot capture remain unwired: the new runtime entry deliberately
cannot publish without the missing browser and all-writer authority.
