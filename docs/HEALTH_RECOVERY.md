# Explicit health recovery

## Persistent format

Provision an operator-owned private parent at `~/.local/state/dalinira/` and
run `python3 -I scripts/health_recovery.py init-store` once. This creates
`~/.local/state/dalinira/health-recovery/` with mode 0700 on a supported
writable persistent filesystem. Preserve this location and include it in
operator-controlled backups. A missing or unsafe store blocks new prepares.

New same-boot and cross-boot proposals print a plan path under `plans/`. The
plan binds a SHA-256 manifest for the imported resolution, cross-boot review
and attachments. Input paths in those manifests are provenance labels.
Prepare reads the inputs, and later validation uses only the bound bytes in
the store. Apply copies those bytes into the final session with its original
STOP snapshot, plan, operator approval, receipt and state. A historical
session can then validate without the staging package. Use
`verify-plan --plan <printed path>` before submitting an approval.

Apply preserves a durable, single-use intent beside the existing STOP.
Recovery, legacy evidence registration, Guard checkpoints and code
upgrade activation share the following publication protocol.

- **COMMITTED** requires a complete token bound to the intent and an
  independently checkable result. The publisher syncs its payload, renames
  the token and syncs the same open parent directory. Its caller records
  the successful return of this storage operation in an observation bound
  to its operation ID and both hashes. Guard checks the token and result,
  verifies the current directory with fsync, then rereads the same bytes.
  This observation asserts a particular storage call returned, independent
  of whether the CLI later returned an exit code to its caller.
- **INCOMPLETE** covers missing or invalid transaction data and mismatched
  bindings. No protected command starts.
- **INDETERMINATE** covers an intact token without an observation for that
  operation, or a durability check that fails. No protected command starts.
  A later successful fsync cannot reconstruct the original observation.
  In particular, a visible token after EIO or process death does not
  authorize a command. Neither blocked status allows automatic replay.

`publication-status --commit <path>` prints the gate status, operation ID,
intent SHA-256 and commit SHA-256. Scope-specific Guard checks still
validate the entire STOP, approval, receipt, chain and journal.

For an indeterminate transaction, keep the original files. Review the
exact bound bytes, the original approval and the storage incident.
An operator can independently verify the persisted bytes, then submit a
separate result with `record-publication-result --commit <path>
--operator-result <json> --evidence <json>`. A later fsync or a cached read of
the same files, by itself, does not establish independent persisted
readback. The operator owns that assessment and should leave the
transaction indeterminate when it cannot be supported.

The evidence JSON contains `operationId`, `intentSha256`, `commitSha256`,
`method` set to `independent-persisted-readback`, and a written
`assessment` describing the independent readback. The operator-result
JSON contains those three identifiers, `schema`
`dalinira-health-recovery-v1`, `action`
`resolve-indeterminate-publication`, `operator`, `statement`, and
`evidenceSha256` for the exact evidence file bytes. The exact statement is
“I independently verified the persisted transaction and its bound evidence;
record this outcome without repeating apply.” This command appends only
the separately bound result and its evidence. It cannot authorize a
missing or corrupt token, or change the original approval or reservation.
Real readback is an operator assertion checked for its bindings, not a
physical storage guarantee manufactured by the program.

Repeated Guard updates use a fresh nonce, so an earlier result cannot
authorize a later update with identical state bytes. This applies to
the first update of a historical state. Back up the current intent, token
and applicable observation or operator result with the state. Separately
retain results of operator adjudication as audit evidence.
If switching code is interrupted, preserve all records and keep Guard work
paused for operator review. An older runner is eligible for rollback only
before any new-format publication was attempted against the live chain.
This includes a new checkpoint on a historical successor.

### Historical temporary evidence

The historical chain keeps its original bytes and path references.
The CLI audits historical plans and requires a new persistent proposal
for every new apply.
`prepare-legacy-evidence --plan <historical plan> --role evidence --role review
--out <new record>` produces a record bound to the exact plan hash, roles,
paths and content hashes. These roles refer to `resolution.json` and
`review.json`. The operator supplies a separate JSON approval with
`schema`, `action: approve-legacy-evidence`, `compatSha256`, `operator`,
`statement`, `approvedAt` and `expiresAt`. The exact statement is
“I reviewed the exact legacy plan, original evidence paths and SHA-256 values;
authorize these byte-identical evidence copies.” Use the existing one-hour
approval rules. `install-legacy-evidence` checks the record, approval and
original plan before copying the exact files. It takes `--plan`, `--record`,
`--approval` and the authorized roles via `--resolution` and `--review`.

The Guard can use these copies only when the original path under `/tmp` is
missing. An altered original, unapproved mapping, changed mapping or wrong
copy refuses validation. STOP, reservation and active state paths have no
compatibility fallback. New code upgrade records use `upgrades/`. Historic
upgrade records retain their original bytes. The code upgrade approval step
remains separate from Recovery approval and compatibility registration.

### Journal archive and backup

`archive-journal --boot <32-character boot ID>` stores a byte-bound export
with a summary of the observed journal and its sequence gaps.
`verify-journal-archive --archive <path> --sha256 <index hash>` verifies its
bytes and recomputes the summary. This archive is audit evidence. Live
prepare, apply and Guard checks continue to require the existing live journal
input. Historical gaps remain unverifiable. Review journal disk allocation
and retention separately before changing system settings.

`backup-chain --state <current successor state> --out <new backup directory>`
captures the validated chain and registered journal archives. Keep its
printed SHA-256 separately from the backup. Stop guarded work before backup
to prevent an advancing cursor from invalidating the snapshot.
`stage-backup --backup <directory> --sha256 <index hash> --out <new directory>`
verifies and stages the same bytes without installing any active state.
For an on-disk recovery, inspect the staged copy in a separate audit
environment. Compare its latest cursor and reservation against independent
records before any operator-approved restoration. An older backup cannot
replace active state or silently initialize a cursor.

The rest of this document describes the original protocol and the security
checks that both formats retain. New commands use the persistent plan path.

This is an opt-in, same-boot recovery protocol. It does not clear a STOP,
initialize a replacement cursor silently, or start a test/browser. The ordinary
guard still rejects every original latched state. Actual activation needs a
separate operator approval of an eligible, concrete proposal.

The current historical proxy STOP is **not eligible for the same-boot path**:
its boot differs from the current boot and the old journal is unavailable.
Since 2026-11-17 it can only be considered through the separate
[cross-boot mode](#cross-boot-recovery-v2-mode-2026-11-17), which records that
missing history as unverifiable. No real proposal, approval or apply exists
for it yet; each needs a separate operator decision.

## Preconditions

- A regular operator-owned STOP state, with no group/world write access,
  symlink or hard-link alias; original bytes remain unchanged.
- Artifact parent directories must also be operator-owned, non-symlink and
  not group/world writable. Use a private audit directory for proposals and
  approvals; shared writable output locations are refused.
- Reviewed resolution evidence for that exact state SHA-256 and STOP-text
  SHA-256. Evidence must say `status: PASS`, `conclusion: resolved`, explain
  the correction, and bind 1–64 absolute evidence-file paths and their hashes.
- The original boot is still current. No cross-boot reset, archive fallback
  or lost-anchor waiver is supported in v1.
- Same-boot chaining (code upgrade 2026-11-22): the source may be a recovered
  successor that latched later in the same boot. Its complete prior audit
  chain must validate (the same `validate_successor` walk the guard uses, up
  to the guard's link limit), and the new interval starts at that successor's
  own cursor with every check below unchanged. It removes only the reboot that
  cross-boot chaining needed; each link still needs evidence and a separate
  operator approval.
- The live journal starts at the exact saved anchor. Its complete interval
  has one stable journal sequence identity (`s`), the same boot (`b`), and
  contiguous sequence numbers (`i`). Opaque cursors, missing middle records,
  mixed streams, partial/bounded-read failures and unexpected metadata reject
  recovery. This conservative limitation may reject a legitimate mixed-stream
  journal; it never assumes that missing records were harmless.
- Every entry after the old STOP checkpoint passes the existing classifier.
  A later core-dump completion or driver warning is not automatically part of
  an approved incident. There is no error whitelist, quiet-period amnesty,
  priority downgrade or approval that can override a new fault.

Resolution manifest schema (example placeholders, **not a real approval**):

```json
{
  "status": "PASS",
  "conclusion": "resolved",
  "explanation": "Reviewed cause, correction and regression evidence",
  "sourceStateSha256": "<exact original file digest>",
  "stopSha256": "<SHA-256 of the original stopped string as UTF-8>",
  "files": [{"path": "/absolute/evidence.log", "sha256": "<exact digest>"}]
}
```

The tool verifies bindings and integrity. It does not interpret a test log as
scientific proof of a hardware repair. The operator must assess that evidence.

## Phase 1: inspect and propose

`inspect` is read-only and does not authorize anything:

```sh
python3 scripts/health_recovery.py inspect --source /absolute/original-state.json
```

Only for an eligible incident, prepare a proposal:

```sh
python3 scripts/health_recovery.py prepare \
  --source /absolute/original-state.json \
  --evidence /absolute/resolution.json
```

`prepare` writes only the exclusively created proposal. It binds original
state, resolution manifest/files, both recovery/guard code versions, reviewed
journal prefix, same boot, single-use reservation path, and successor path.
It prints the exact proposal SHA-256. It does not change state or reserve an
activation. Existing output is never overwritten.

## Phase 2: separate operator approval

After reviewing the concrete proposal and evidence, the operator supplies a
separate owned, non-group/world-writable JSON file. The tool has no command to
generate or auto-approve this file. Approval is exact-plan-bound and expires
within one hour; activation must also be within one hour of preparation.

```json
{
  "schema": "dalinira-health-recovery-v1",
  "action": "approve-recovery",
  "planSha256": "<exact proposal file digest>",
  "operator": "<reviewing operator>",
  "statement": "I reviewed the STOP resolution evidence and complete journal interval; authorize this one recovery.",
  "approvedAt": 0,
  "expiresAt": 0
}
```

Use actual integer Unix times in an actual approval. The zeros above are
deliberately invalid. This local audit protocol trusts the operator and OS
file ownership; it is not a cryptographic proof that a human authored JSON,
nor a boundary against a malicious process already running as that operator.
Synthetic test approvals are restricted to temporary test fixtures.

## Phase 3: explicit activation (not performed in this task)

```sh
python3 scripts/health_recovery.py apply \
  --plan /absolute/new-proposal.json \
  --approval /absolute/operator-approval.json
```

Activation acquires the original guard's lock without truncating it and
revalidates original bytes, evidence, code, approval time, boot and the live
journal. The approved prefix must still match byte-for-byte in its canonical
digest; all newly arrived records are checked. Any new problem refuses
activation. Ordinary clean tail records may extend the audited checkpoint.

Only then does it exclusively create a private successor directory containing:

- `original-stop.json`: exact unchanged source bytes;
- `plan.json`, `approval.json`: exact reviewed inputs;
- `receipt.json`: bound input hashes, activation time, full applied interval
  count/digest, boot and exact initial cursor;
- `state.json`: the new monitored state, referencing that receipt.

The original STOP file is never edited. A read-only, exclusive-use reservation
`<source filename>.recovery-<source SHA-256>.json` is added beside it **before**
a usable successor state is published. That path is explicit in the proposal.
No attempt overwrites an existing directory/reservation. A failed partial
publication is retained for review; there is no automatic cleanup or retry.
The source lock plus reservation prevents concurrent/replayed activation of
that source. The tool never launches a command or changes the desktop runner.

## Continued guard enforcement

The regular `Health.check()` verifies recovered-state audit bindings before
monitoring: original STOP snapshot/source, explicit approval, resolution/code
hashes, reservation, target path and boot. Missing/altered audit data produces
a new STOP in the successor; it cannot fall back silently to a legacy state.
Recovered journal checks also reject sequence gaps. Every new crash/warning,
read failure or timeout still invokes normal fail-stop handling.

An error between activation and the first guard invocation is covered from
the retained cursor. Apply success itself is **not** Health PASS or desktop
acceptance. The successor must pass the ordinary guard before an authorized
test starts. Code/evidence changes invalidate the audit rather than silently
grandfathering it. Recovery of a subsequently stopped successor is unsupported
in v1, so a new STOP cannot discard prior history through recursive recovery.

## Current operational boundary

For the real historical STOP, inspect remains BLOCKED. No real proposal,
approval, reservation, successor or cursor update was created. Same-boot
synthetic positive-path tests do not certify this real cross-boot case.
Recovering it would require a separately reviewed continuity/boot-transition
policy backed by complete records and GPU-resolution evidence. This mechanism
does not implement an approval that waives missing history.

## Cross-boot recovery (v2 mode, 2026-11-17)

A reboot ends the old journal interval, so continuity cannot be *proven*.
Cross-boot mode never pretends otherwise: it records every unprovable
interval as `unverifiable` in the plan and needs a different, explicit
approval statement that acknowledges it. The same-boot path above is unchanged.

```sh
# 1. read-only: draft of every finding and gap (not a review, not an approval)
python3 scripts/health_recovery.py history --source /abs/state.json --out /abs/private/draft.json
# 2. operator/assessor writes the exact review (below) and resolution evidence
# 3. proposal only
python3 scripts/health_recovery.py prepare-cross-boot --source /abs/state.json \
  --evidence /abs/resolution.json --review /abs/review.json \
  --snapshot /abs/private/evidence/SNAPSHOT.json
# 4. separate approval with CROSS statement, then apply (same command as v1)
```

What the tool checks (all streamed, bounded: 128 MiB/boot, 120 s, 4096 findings):

- **Original STOP**: unchanged bytes, no hard-link alias, resolution evidence
  bound to its exact SHA-256 (same schema as v1).
- **Boot inventory** (`journalctl --list-boots`): ordered, unique, the current
  boot is the newest; the STOP time must not fall inside another boot.
- **Every retained boot after the STOP** is read completely with the strict
  field rules. The source boot (if retained) must still contain the exact
  anchor. Recorded, never hidden: `source-boot-not-retained`,
  `in-boot-sequence-gap`, `unlinked-boot-boundary` (next boot's first
  sequence number is not previous last + 1 in the same stream),
  `anchor-not-linked`, `prior-boot-start-not-retained` (retained part of a
  prior boot starts after its first 10 s), `no-kernel-records`,
  `kernel-messages-lost` (journald `/dev/kmsg buffer overrun`). In the
  current boot, missing kernel records or a kmsg overrun refuse recovery.
- **Every finding** (unchanged `problem()` classifier; historical records with
  a field above the live 64 KiB bound become mandatory *critical* findings
  bound by their full-record hash) must appear exactly once in the review,
  keyed by boot + cursor + SHA-256 of the message, with a written assessment.
  Missing or extra records refuse. There is no pattern, wildcard or category key.
- **Current boot**: read from its first record (first monotonic timestamp
  ≤ 10 s), one contiguous stream. A driver/GPU/crash/compositor/coredump or
  oversized record after the first 120 s of the boot **refuses recovery**;
  such records can only be acknowledged during driver initialisation.
- **apply** re-reads everything: prior-boot history must be identical to the
  plan, the current-boot prefix digest must match, and *any* new finding after
  the reviewed prefix refuses. Clean records extend the cursor.

Review schema (placeholders; **not a real review**):

```json
{"schema": "dalinira-health-recovery-v1", "kind": "boot-history-review",
 "sourceStateSha256": "<exact original state digest>",
 "records": [{"boot": "<32 hex>", "cursor": "<exact cursor>",
              "messageSha256": "<from the history draft>", "assessment": "<written review>"}],
 "files": [{"path": "/absolute/assessment-evidence", "sha256": "<digest>"}]}
```

**Evidence snapshots (required in cross-boot mode).** Every file named by
the resolution manifest and by the review must be a copy inside one snapshot:

```sh
python3 scripts/health_recovery.py snapshot --out /abs/private/evidence FILE...
# then: prepare-cross-boot ... --snapshot /abs/private/evidence/SNAPSHOT.json
```

`snapshot` reads and validates every source first (operator-owned, not
group/world writable, final component not a symlink, size bound), and only
then exclusively creates a new 0700 directory, writes each copy with
`O_EXCL|O_NOFOLLOW` as 0400 and a 0400 `SNAPSHOT.json` (source, copy path,
SHA-256, size). The plan binds the manifest's SHA-256. On every prepare, apply
and guard check the whole snapshot is re-verified: directory exactly 0700 and
operator-owned, every member a regular single-link 0400 file (a symlink or hard
link refuses), contents equal to the recorded hashes, no extra or missing files,
and every bound evidence path present in it with the same digest. Later edits
of the *source* files (for example a test fix) therefore do not affect a
recovered successor, while any edit of the snapshot latches a STOP. This is a
local-operator trust model: a same-UID process could chmod and rewrite a copy,
which the hash checks then detect.

Cross-boot approval statement (exact):
`I reviewed the STOP resolution evidence, every listed boot-history record and the unverifiable history gap; authorize this one cross-boot recovery.`

A v1 statement cannot approve a cross-boot plan.

**Chaining:** a successor that later STOPs (e.g. `boot changed` after the
next reboot) can itself be the source of a new cross-boot recovery only if
its complete audit chain still validates (bounded depth 8). Tampering with
any earlier link invalidates every later successor.

**Guard use:** `system-health-guard.py --state <original>` follows the
exclusive reservation `<original>.recovery-<sha>.json` from a latched state
to the successor named there and then *requires* a recovery audit: a
reservation that points to a state without a valid chain latches a new STOP.
Without a reservation the original latched STOP applies exactly as before.
`safe-gui-test.sh` therefore needs no change. The successor's lock is taken
in addition to the original's. No classifier rule, bound or fail-stop
behaviour changed.

Run the motorless tests through the existing isolation wrapper:

```sh
PYTHONDONTWRITEBYTECODE=1 nice -n 19 ionice -c3 \
  python3 scripts/isolated-test-run.py python3 scripts/test_health_recovery.py
PYTHONDONTWRITEBYTECODE=1 nice -n 19 ionice -c3 \
  python3 scripts/isolated-test-run.py python3 scripts/test_health_recovery_cross_boot.py
```
