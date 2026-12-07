# Incremental refresh performance (one-line edit to one .as file)

Work item WI-2225. Branch `incr-integration`. Target (Scott): a one-line edit to
a leaf file with no other connections refreshes in under 1 s. Status: not met;
this doc is the full cost picture so the next pass does not start from scratch.

## How to measure

- Scratch repo: copy of PrjCruise `Script/` plus `Plugins/UmgDesignSystem/Source`
  (7218 functions, ~87 MB db). Built by `.claude/refresh-timing.sh` (untracked);
  lives at `C:/Users/scott/AppData/Local/Temp/hf-scratch/timing/rep`.
- `docs/perf/incremental-route-check.sh`: warm daemon, append a comment to
  `CruiseCameraConfig.as`, time `index_repository` full / fast / fast / moderate.
- `docs/perf/incremental-profile.sh <exe> <outdir> <modes...>`: per-bucket
  profile. Env: `CBM_PROFILE=1` (pass timings), `CBM_LOG_TS=1` (wall-clock `t=`
  prefix and `e2e.mark` stage lines). Log lines to read: `pipeline.route`,
  `pass.timing`, `delta.final_manifest`, `delta.staging_close`,
  `pass.semantic.delta_closure`, `pass.importance_delta`.
- Measure on a QUIET machine: other agents building roughly doubles every
  CPU-bound bucket (round 3's post-fix run read 4.6 s vs 3.0 s for that reason).
- Scratch repo has no `.git`; a real git repo adds git spawns (see below).

## History (wall ms, one-line edit, warm daemon)

| Stage | Wall |
|---|---|
| Before: fast over stored full DB promoted to full rebuild | 9000-20000 |
| Round 1 (A route via closure_repair, B skip sim/semantic + dirty importance, C sealed clone, D cached exe fingerprint) | ~3500 |
| Round 2 (file-copy staging, unsynced WAL switch) | 2800-3800 (no visible gain) |
| Round 3 (no git spawn in non-git tree, monitor stop slices) | 2800-3300 measured pre-fix; fix gain est. 250-450, unconfirmed |
| Round 4 (R4a/b/c merged, 2f0a4fe9) | see "Round 4 result" below |
| Round 5 (importance plan pins, background stage flush; incr-r5) | 2200-2900 on a noisy machine; publish -150..-250, importance -140; see "Round 5 result" |
| No-edit `fast` call | ~925 (R4: 539) |

## Bucket table (round 3 pre-fix, `fast`, 3015 ms wall)

| Bucket | ms |
|---|---|
| Exe load to process_start (329 MB exe) | 71 |
| CLI identity/cohort/coordination | 55 |
| CLI -> daemon IPC | 44 |
| Daemon -> worker spawned | 14 |
| Worker process start + memory init | 110 |
| fast promoted to effective full, git context resolve | ~100 (5 after r3) |
| Discover (requested mode) | 154 |
| Baseline fresh manifest (git + discover + hash) | ~157 |
| Rediscover at effective mode -> route | 60 |
| Closure plan (extracts changed file) | 66 |
| Stage clone 49, open 4, snapshot purge ~45 | ~100 |
| Delta preseed (13139 proxies) | 130 |
| Extract/registry/resolve for 1 file | ~50 |
| Similarity | 15 |
| Semantic edges over all 7218 functions (corpus finalize 87, LSH 104, score 58, tokenize 37; 0 edges produced) | 393 |
| Delta patch | 42 |
| Complexity recompute+store | 53 |
| Importance recompute+store | 167 |
| Final fresh manifest before publish | 186 |
| Close staging store (WAL checkpoint) | ~300 |
| Publish: coverage replace | 179 |
| Publish: seal | 139 |
| Publish: rename | 11 |
| Worker exit, reap, daemon reply | ~135 |
| CLI cleanup (monitor 250 ms idle sleep) | 168-210 (23 after r3) |
| CLI exit to shell | 53 |

Fixed process cost (exe load, spawn, init, IPC, exit) is ~500 ms and is the
floor unless the worker is kept resident or the delta is applied in the daemon.

## What each round changed

- A (71a57537): promoted-mode rediscovery + `closure_try_plan` route.
- B (78febd1f): skip similarity/semantic passes when no new Function/Method
  (`delta_new_id_floor`); dirty-only importance rescore.
- C (4dd1b4bd): `cbm_store_open_path_sealed_clone` (skip init_schema/user
  indexes on a schema probe), Windows `CopyFileW` clone.
- D (816addb9): exe build fingerprint cached in `<cache>/build-fingerprint.cache`
  (hashing the exe cost 1.7-2.1 s per process).
- R2 (1052bb8c, 60dbce02): `cbm_store_copy_sealed_path` file-copy backup with a
  `staged_copy_readable` probe (corrupt main falls back to sqlite backup, keeps
  `backup_failed_*` tests); `synchronous=OFF` during WAL switch.
- R3 (19be6e76): `.git` presence check before spawning git; maintenance monitor
  stop in 10 ms slices; `CBM_LOG_TS`/`e2e.mark` timing.
- R4c (594d2f1e): one discovery shared by baseline manifest and routing; final
  pre-publish check reuses baseline hash when size+mtime match and mtime is >3 s
  older than baseline walk start; git context 7 spawns -> 2 (combined rev-parse,
  fallback on git <2.31 or odd output).
- R4b (fae914ef): complexity/importance write only changed rows; coverage
  upsert instead of delete+reinsert; deferred checkpoint at staging close (seal
  is the only checkpoint); importance scored via temp table, no full-node scan.
- R4a (b670da4b): semantic scoring restricted to pairs that can affect edited
  functions' edges (`CBM_SEM_DELTA_FULL=1` forces old scorer); doc-only
  semantic pass skipped on delta route.

## Remaining costs and what would remove them

1. Semantic edges corpus finalize/LSH/tokenize (~230 ms): need a persisted
   corpus + LSH signatures updated per changed file. Changes semantics (IDF
   drifts as corpus changes), so needs a design decision.
2. Delta preseed 13139 proxies (130 ms): resolution needs every registry name;
   lazy needs on-demand DB lookups (resolution redesign).
3. Fixed process cost ~500 ms: keep a resident worker / apply small deltas in
   the daemon process instead of spawning a worker + staging copy.
4. Staging copy of an 87 MB db (clone ~50, background flush 235-448 off the
   critical path, publish open 110-190, seal ~30 after R5): in-place delta in
   the live WAL db under one transaction would drop clone, flush, reopen
   checkpoint, seal and rename.
5. Coverage shadow rebuild still runs when zero failures (fingerprint key not
   stored in that case).
6. Importance: fixed in R5 (plan pins, 2-4 ms). Any new query on `nodes`/
   `edges` must pin its plan or the store needs `ANALYZE` data: there is no
   `sqlite_stat1`, so the planner guesses.

## Risks to remember

- Same-size file replaced with preserved old mtime passes the final check
  (pre-existing blind spot in change detection).
- Non-git detection treats "no .git marker in any parent" as not-git.
- Semantic delta result equals the previous delta pass, not a full rebuild
  (old functions scored from thin stand-in nodes; gap pre-dates this work).
- Test builds: ASan test-runner compile is ~1.5 h serial; reuse it.

## Round 4 result (2f0a4fe9, quiet machine, `docs/perf/incremental-profile.sh`)

Suites: pipeline 561 passed 1 skipped (incl. new
`pipeline_semantic_delta_closure_matches_full_scorer`), store_pragmas 14,
importance 13, daemon_runtime 50 passed 1 skipped. c_lsp/extraction not run.

Wall for one-line edit: 2075-2157 ms typical, one outlier 4108 ms. No-edit
`fast`: 539 ms (was 925). Worker in-process time ~1.75 s of the ~2.1 s wall
(~350 ms is CLI + daemon + spawn + reply).

| Bucket (run 4, `fast`) | ms |
|---|---|
| pipeline.route -> clone -> purge -> preseed done | ~0 / 51 / 40 / 133 |
| incr_semantic_edges (still whole-corpus; scoring cut only) | 327 |
| delta patch | 64 |
| complexity store (written=4 of 7218) | 51 |
| importance store (written=6, symbols=38) | 138-150 (still slow: query plan not fixed) |
| final manifest | 60 |
| staging close | 5 (was ~300; WAL work moved into publish `writes`) |
| **publish `writes` block** | **370-414 (outlier run: 1326)** |
| coverage_replace | 11 (was 179) |
| seal | 29-53 (outlier 206) |
| publish total | 423-494 (outlier 1563) |

Findings:
- Coverage replace (-170) and seal (-100) are fixed. Staging close fell but the
  deferred checkpoint reappears as publish `writes` (370-414 ms, spiky to 1.3 s):
  the WAL recovery/copy of the staged DB into the live DB is now the biggest
  single bucket. Next target: avoid it by applying the delta in place, or
  checkpoint cheaply before close.
- Importance store still ~140 ms for 6 written rows: the cost is in finding
  candidates, not writing. Needs EXPLAIN QUERY PLAN on the temp-table scoring.
- Semantic edges ~300 ms unchanged: corpus/LSH/tokenize over all functions.
- Spiky outliers (publish 1.3 s, seal 206 ms) look like fs/AV stalls on the
  87 MB file; reproduce with several repeats before treating as code.
- Remaining ceiling with current design: ~2.0 s; sub-second needs in-place
  delta (no clone/seal/rename/`writes`), resident worker, persisted corpus.

## Round 5 result (incr-r5, `docs/perf/incremental-profile.sh`, runs 2-4 `fast`)

Changes:
- Importance (`pass_importance.c`): the store has no `sqlite_stat1`, so the
  planner chose `idx_nodes_file` for `COUNT(DISTINCT file_path)` and scanned
  whole-project index ranges; the dirty-capture join walked every
  CALLS/USAGE/TESTS edge via `idx_edges_type`. Plans pinned with
  `INDEXED BY idx_nodes_name`, `+project` and `CROSS JOIN` (dirty names
  outermost). sqlite3 CLI on the real DB: 101 ms -> 2 ms.
- Stage flush (`pipeline_incremental.c`, `compat_fs.c` `cbm_flush_file_path`):
  the `writes` cost was not the WAL (10.6 MB) but the first fsync of the
  CopyFileW clone, which left all 87 MB dirty in the OS cache. A side thread
  flushes the clone right after `delta.clone`, overlapping the ~1.3 s of delta
  CPU work; joined before staging close and on every exit path. Durability is
  unchanged (seal still fsyncs under FULL before rename).
  `CBM_STAGE_NO_BG_FLUSH=1` disables it (A/B in one binary).
- Diagnostics: `publish.timing block=open` (the reopen + its PASSIVE checkpoint,
  previously counted in `writes`), `delta.staging_wal bytes=`,
  `delta.stage_flush rc flush_ms wait_ms since_clone_ms`,
  `store.seal_checkpoint wal_frames=` (0: the reopen already checkpointed).
- `incremental-profile.sh`: root overridable via `CBM_PROFILE_ROOT`.

| Bucket | R4 | R5 no flush (A/B) | R5 |
|---|---|---|---|
| importance store (symbols=38, written=6) | 138-150 | 2-3 | 2-4 |
| publish open (reopen + checkpoint) | in `writes` | 280-396 | 110-193 |
| publish writes | 370-414 | 4 | 3-8 |
| seal | 29-53 | 28-38 | 26-36 |
| publish total | 423-494 | 343-471 | 176-315 (one 834) |
| stage flush (side thread, wait_ms) | - | - | 235-448 (wait 0) |

Wall (one-line edit) was 2.2-2.9 s with the flush and 2.2-2.7 s without on this
run set; no-edit `fast` was 549-976 ms. The machine was not quiet (R4 measured
2.1 s with the same script), so the ~250 ms bucket gain is not yet visible end
to end. Repeat on a quiet machine before quoting a wall number.

Left in publish `open`: ~110-190 ms of reopen + PASSIVE checkpoint of the
10.6 MB WAL plus its fsync. Reusing the staging connection only moves that
checkpoint into the seal; removing it needs the in-place delta (item 4).

## Round 6a: in-place delta (`CBM_INCR_INPLACE=1`, branch `incr-r6a`)

Toggle: set `CBM_INCR_INPLACE=1` in the environment of the process that runs
the pipeline. For a daemon, export it before `daemon start` so the worker
inherits it (`docs/perf/incremental-profile.sh` passes it through when
exported). Unset or `0` means off, and the route is byte-identical to round 4.
It is read with `cbm_safe_getenv`, the same way as `CBM_SEM_DELTA_FULL`. It is
not a config key, because the config store lives only in the CLI process.

What it does: the closure-repair route opens the live DB
(`cbm_store_open_path_inplace`) and takes `BEGIN IMMEDIATE`. It then runs the
same purge, patch, complexity, importance, surfaces and metadata writes inside
that one transaction, finishing with `cbm_pipeline_publish_inplace`, which runs
the integrity check and then `COMMIT`. While the outer transaction is open,
the store rewrites every inner `BEGIN`/`COMMIT`/`ROLLBACK` to
`SAVEPOINT`/`RELEASE`/`ROLLBACK TO cbm_inner`, so the existing helpers nest
unchanged. Clone, staging open, staging close, the publish `writes`
checkpoint, seal and rename are all gone. Log line: `delta.inplace` with
phase `begin`, `declined` (reason) or `commit` (rc, ms).

Journal mode: the live DB stays in rollback-journal (DELETE) mode, not WAL.
Switching a sealed DB to WAL fsyncs the header (200-650 ms on NTFS). The query
side's graph_mem cache also only applies to a sealed rollback-journal DB. A
rollback journal still gives one atomic commit, and an interrupted commit
leaves a hot `-journal` that SQLite rolls back on the next open. That file is
the crash marker. `synchronous=FULL`, `busy_timeout` 10 s.

Fallback:
- Before any write: open failed, lock busy, more than 32 purge files
  (`CBM_INCR_INPLACE_MAX_FILES`), or more than 5000 nodes on the purge paths
  (`CBM_INCR_INPLACE_MAX_NODES`). Any of these logs `declined` and continues
  on the staged clone.
- After writes have started: any failure rolls the transaction back and returns
  the same result the staged route returns (FORCE_FULL_REINDEX, or
  PERSIST_FAILED from publish). Retrying the staged route at this point is not
  safe, because pipeline state (doc-link rows, unresolved calls) has already
  been consumed. The live file is unchanged either way.

Expected bucket change versus round 4 (run 4, `fast`). Not yet measured;
replace with the profile run:

| Bucket | R4 ms | R6a expected |
|---|---|---|
| clone + staging open | ~51 | ~5 (open + BEGIN IMMEDIATE) |
| staging close | 5 | 0 |
| publish `writes` (WAL copy into live) | 370-414 | 0 |
| seal + rename | 29-53 + ~11 | 0 |
| COMMIT (journal fsync of touched pages) | - | to measure |

Test: `pipeline_incremental_inplace_matches_staged` (suite pipeline). It runs
the same edit with the flag off and on, requires CLOSURE_REPAIR on both and
the in-place route on the second, and compares every node (label, qn, file,
lines, properties) and every edge (type, source qn, target qn, properties). It
also checks that the live file is still `journal_mode=delete` with no
`-journal` left behind.

Risks:
- A reader holding a long read transaction blocks COMMIT (it needs EXCLUSIVE)
  for up to the 10 s busy_timeout. After that the delta rolls back into a full
  rebuild. MCP read batches are capped at 100 ms, so this should be rare.
- The in-place publish duplicates the delta branch of `publish_staged_impl`'s
  metadata writes (left alone while R5 reworks it). A new generation-metadata
  write must be added to both.
