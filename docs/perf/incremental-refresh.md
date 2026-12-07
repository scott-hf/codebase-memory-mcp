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
| Round 6b (resident worker, `CBM_RESIDENT_WORKER=1`, opt-in) | ~60-130 saved per refresh; below run-to-run noise, see "Round 6b" |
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

## Round 6c: persisted semantic corpus (implemented, flag default off)

Design on branch `incr-r6c`; implementation on `incr-r6c2` (see "Round 6c
implementation" below). Flag: `CBM_SEM_PERSIST_CORPUS=1` (read like
`CBM_SEM_DELTA_FULL` via `cbm_safe_getenv`), default off.

Findings (src/semantic/semantic.c, src/pipeline/pass_semantic_edges.c,
src/pipeline/pipeline_delta.c):

1. IDF is not the only corpus-wide dependency. `cbm_sem_corpus_finalize`
   builds each token's `enriched_vec` by a two-pass random-reflective-indexing
   co-occurrence (`finalize_pass1`, `finalize_pass2`, blend, normalize) over
   every document. Every function's `ri_code` (IDF-weighted sum of enriched
   vectors, phase 4) and therefore its LSH signature depends on the whole
   corpus to second order. "Recompute weights lazily from stored df counts"
   gives exact TF-IDF terms but NOT exact `ri_code`/signatures; there is no
   cheap exact incremental update of the enrichment.
2. The delta route's corpus is a PROXY corpus. `cbm_delta_preseed` seeds
   old functions as id/label/name/qn/file_path proxies with no project-wide
   edges, so their tokens are name/qn/path only (no signature, `bt`, callers).
   A corpus persisted by a FULL run therefore never equals what the flag-off
   delta route computes, and reusing it cannot be "identical flag on vs off"
   (it would be closer to a full rebuild, which is a different contract).
3. Corpus tokens/IDF are already persisted per project (`token_vectors`,
   phase 3c) and per-function int8 RI vectors (`node_vectors`, phase 4); the
   missing pieces for reuse are tfidf terms, `ri_code` (512 B), signature
   (8 B) and the per-document token hash.

Decision: EXACT by validation (memo), not bounded staleness.
- Persist, from whichever run computed them (full, moderate or delta route):
  table `semantic_corpus_memo(project, version, params_hash, docset_hash,
  func_count)` and `semantic_func_memo(project, ord, qn, doc_hash, sig,
  ri_code BLOB, tfidf BLOB)`. `params_hash` covers SEM_LSH_BANDS/ROWS,
  NUM_HYPERPLANES, CBM_SEM_DIM, CBM_RSQ_DIM, threshold, max_edges, mode and a
  memo format version. Created lazily (`CREATE TABLE IF NOT EXISTS`) in the
  semantic pass only.
- Delta route with the flag: phases 1a/1b/2 as today (tokenize ~37 ms is the
  validation cost), then hash each function's ordered token list; `docset_hash`
  = hash over (qn, doc_hash) in canonical qn order. On a match with stored
  `docset_hash` + `params_hash`: skip phase 3 (corpus, ~87 ms), phase 4 and
  phase 5 signatures (~104 ms); load `ri_code`/tfidf/`sig` by `ord`, rebuild
  buckets from signatures (phase5c, sequential, cheap), then R4a's
  `phase6a_score_closure`. Bit-identical by construction (same inputs, same
  order). Any mismatch, missing table, version/param/mode/threshold change:
  run the current path unchanged and rewrite the memo.
- Why not bounded staleness: it changes edges vs flag-off with no oracle to
  bound the error (the enrichment is second order), and the brief requires
  flag-off identity for the exact variant. Staleness remains the only way to
  win when tokens DO change; record it as the follow-up, with a drift metric
  (fraction of docs changed since the last exact rebuild) before adopting it.
- Hit rate caveat: a hit needs every document unchanged. The profiled edit
  (append a comment to `CruiseCameraConfig.as`, refreshed repeatedly) hits
  after the first delta run on that file. A code edit that changes a
  function's `bt`/signature tokens, or editing a different file (its funcs
  become full-form, the previous file's become proxies), misses and pays
  today's cost plus the memo write. Expected win on a hit: ~190 ms of the
  ~327 ms bucket; still above 1 s overall without R6a/R5 work.

Test plan: extend `pipeline_semantic_delta_closure_matches_full_scorer` with
a third DB that runs the edit twice with the flag on (second run must log a
memo hit) and compares SEMANTICALLY_RELATED rows to the flag-off DB with
`sem_same_rows`. Suites: `pipeline`, `store_pragmas`.

### Round 6c implementation

Code: `src/pipeline/pass_semantic_edges.c` (`sem_memo_*`, wired into the
unbatched branch of `cbm_pipeline_pass_semantic_edges`), plus the accessor
`cbm_pipeline_db_path()` in `pipeline.c` / `pipeline_internal.h`.

Toggle: set `CBM_SEM_PERSIST_CORPUS=1` in the indexer's environment (any
non-empty value other than `0`); unset or `0` is today's path, byte for byte.
To drop a memo, delete `<db>.semmemo`; the next flag-on run rewrites it.

Deviation from the design: the two tables live in a sidecar SQLite file
`<db_path>.semmemo`, not in the project database. The pass has no store
handle, and the database file is replaced after the pass on both routes (the
full route publishes a fresh dump; the delta route clones a staging database
before the pass and publishes it over the live file), so rows written into it
here would not survive. The memo validates itself by content, so it needs no
graph generation. `semantic_corpus_memo` gained `payload_hash` (XXH3 over the
stored sig/ri_code/tfidf bytes) to reject a torn or edited row.

Behaviour:
- Saved by every flag-on, non-doc-only, unbatched run that did not hit (full,
  moderate or delta route), after phase 5 (`5m_corpus_memo_save` profile
  mark, `pass.semantic.corpus_memo_saved` log).
- Loaded only on the closure-delta route (`delta_new_id_floor > 0`). Every
  check (version, `params_hash`, `func_count`, `docset_hash`, then per row
  `ord`, qn, `doc_hash`, blob sizes, and `payload_hash`) must pass;
  otherwise the run logs `pass.semantic.corpus_reuse hit=0 reason=<why>`,
  computes as today, and rewrites the memo.
- On a hit (`pass.semantic.corpus_reuse hit=1 reason=match`): phases 3
  (corpus), 4 (TF-IDF/RI) and 5a/5b (hyperplanes, signatures) are skipped;
  buckets are rebuilt from the loaded signatures (`phase5c`), then R4a's
  closure scorer runs unchanged. The corpus stays NULL, which also skips the
  3c token-vector and phase-4 node-vector export and phase 6c: the delta
  publish reads none of them (`cbm_delta_patch` writes no vectors; doc
  candidates stay in place), so output is identical to flag off.
- `params_hash` also folds probes of the pretrained random-index table and the
  RSQ rotation (`cbm_sem_random_index`/`cbm_rsq_encode` of a fixed token), so
  a binary with different fixed tables does not reuse another binary's memo.
  An algorithm change that keeps those probes equal (for example a new
  enrichment formula) must bump `SEM_MEMO_VERSION`.

Test: `pipeline_semantic_delta_closure_matches_full_scorer` gains a third DB
(full index, warm-up edit that misses and saves, then the shared edit) that
must take the closure route, log `hit=1`, and publish the same
SEMANTICALLY_RELATED rows as the flag-off DB.

Buckets (CruiseCameraConfig.as comment edit, refreshed repeatedly; the
"before" figures are the Round 6 profile above):

| bucket                         | flag off (before) | flag on, hit (after) |
|--------------------------------|-------------------|----------------------|
| 2 tokenize                     | ~37 ms            | pending measurement  |
| 2m memo load (new)             | -                 | pending measurement  |
| 3 corpus                       | ~87 ms            | skipped              |
| 4 TF-IDF/RI vectors            | in ~104 ms (4+5)  | skipped              |
| 5 LSH (5a/5b; 5c on hit)       | in ~104 ms (4+5)  | pending measurement  |
| semantic pass total            | ~327 ms           | pending measurement  |

The "after" column needs the prod build and the profile run (each over the
3-minute worker cap); the primary fills it in.

## Round 6b: resident index worker (opt-in, `CBM_RESIDENT_WORKER=1`)

Toggle: export `CBM_RESIDENT_WORKER=1` in the daemon's environment before
`daemon start` (the daemon reads it per request; the CLI's environment does not
matter). Optional `CBM_RESIDENT_WORKER_IDLE_S` (default 120, capped at half the
worker quiet timeout, floor 1). Unset or any other value: behaviour is exactly
the old one-shot worker; no resident code path runs and no resident log mark
is written (`tests/test_resident_worker.py` checks both).

Design:
- The resident is the same supervised worker process, started with an extra
  `--index-worker-resident <dir>` argument (`<cache>/logs/resident*.d`). The
  first job comes through argv as before. After writing its response the worker
  frees the server, releases its project leases, writes `<response>.done` and
  polls `<dir>/job.json` every 2 ms. The daemon submits a later job by writing
  `job.tmp` and renaming it to `job.json` (line 1: response path, rest: args).
  The worker claims it by renaming to `job.taken`, then runs it with a new
  server, scope and leases. No graph, registry or DB state is cached between
  jobs.
- Eligible requests (`application_resident_eligible`): flag on; mode `fast` or
  `moderate`; project DB already exists; no recovery marker or quarantine file;
  no resource-limit policy, because those need a publication fence per spawn.
  Anything else spawns the normal worker. An ineligible request for a project
  with a parked resident (for example `full`) retires that resident first.
- Daemon registry: up to 4 parked residents, one per project. A resident is
  parked only after a clean job (CLEAN, exit 0, response accepted, not
  cancelled). It is reused only if all of these hold: it is younger than
  half the idle window; the memory slice is unchanged; the exe size and mtime
  are unchanged; the project DB size and mtime still match what was recorded
  at park time; the process is alive and idle; and the submit succeeded. A
  failed check retires it with a `reason`.
- Fallback: if the resident ends before claiming the job (`job.json` still
  there), the daemon logs `daemon.resident.fallback reason=not_taken` and
  starts the ordinary worker with the same args, budget, policy and duration
  origin. A resident that fails to start logs `reason=start_failed` and spawns
  normally. A job that was claimed and then failed is reported as that job's
  failure, as before, and is never re-run.
- Log marks: daemon `daemon.resident.spawn|reuse|retire|fallback` (`project`,
  `reason`) and `index.supervisor.resident_job_done`. Worker
  `index.worker.resident.ready|job seq=N|exit reason=idle|maintenance|bad_job|job_failed`.
  The worker lines are kept in the worker log only when `CBM_PROFILE=1`.

Why isolation is unchanged:
- Memory: it is the same process in the same Job Object with the same memory
  cap. The cap covers the whole process lifetime, so a leak that grows across
  jobs is still capped. The idle exit and the reuse window bound how long
  that can build up. A budget change retires the resident.
- Crash containment: a crash in a job is the worker process ending, exactly as
  today. The supervisor reports it for that job and the resident is not parked.
- Cancellation: cancel kills the process tree as before. A cancelled job is
  never parked.
- Quiet timeout and idle shutdown: the resident exits on its own after the idle
  window, which is capped at half the quiet timeout, so the quiet watchdog
  never fires on an idle resident. Daemon shutdown and free retire every parked
  resident first (`daemon.resident.retire reason=shutdown`).
- Maintenance and exe update: the maintenance observer still runs. On cohort or
  update intent an idle resident exits (`reason=maintenance`). A changed exe
  stamp retires it before reuse. The worker's local-transition claim is shared,
  so an idle resident does not block other workers.
- Invalidation: the DB stamp check retires a resident whose DB changed
  underneath it, for example after a full index or a delete. Nothing is cached,
  so this check is defence in depth, not a correctness requirement.

Measured (`docs/perf/incremental-profile.sh`, r3 scratch repo, flag off and
then on, 4 `fast` edits plus 1 no-op each, two rounds; the machine was busy, so
walls are noisy):

| Bucket (ms) | off | on (reused) |
|---|---|---|
| daemon request -> worker running (spawn to first worker log line, vs job claimed) | 63-146 | 8-18 |
| worker run (fast, one-line edit) | 2104-3013 (outlier 4848) | 2003-2669 |
| worker run (no-op) | 253-378 | 265-271 |
| wall, fast edit | 2474-3364 (outlier 5365) | 2358-3138 |
| wall, no-op | 574-740 | 545-641 |

One reused run spent 860 ms between `worker_budget` and `daemon.resident.reuse`,
inside the reuse checks (exe and DB stat, submit write). It did not happen
again in the second round; this looks like a filesystem or AV stall, but it is
unconfirmed.

Result: the handoff saves about 55-130 ms per refresh, which is the spawn and
early worker init. That is smaller than the ~500 ms "fixed cost" estimate,
because most of that cost is the CLI process (exe load, identity, IPC), which a
resident worker cannot remove, and fast_exit had already made worker exit and
reap cheap (tail 14-52 ms). A one-line edit is still ~2.1-2.5 s. The
remaining time is inside the worker pipeline (R5, R6a, R6c). Keeping the
registry and preseed warm across resident jobs would be the next step for this
route; it touches the pipeline, so it was out of scope here.

Known cost: retiring a resident at shutdown kills it, which logs
`index.supervisor.worker_cancelled outcome=killed` once per parked resident.

Test: `python tests/test_resident_worker.py build/c/codebase-memory-mcp.exe`
uses an isolated cache and runtime dir. It runs a full index plus two fast
refreshes with the flag on and checks spawn, reuse, two
`resident_job_done`, `index.worker.resident.job seq=2`, no fallback, and that
all three functions are in the graph. It then repeats with the flag off and
checks that no resident mark appears. Passed on Windows.

## Round 6 combined result (incr-integration 53803884, 2026-12-07)

Edit wall time, ms, one-line `.as` edit, runs 2-5 (`fast`), then no-edit `fast`.
Script: `docs/perf/incremental-profile.sh`, `full fast fast fast fast noop`, one daemon per config.
Machine was not quiet (builds ran earlier; base ran first and was cold/noisy), so differences under ~500 ms are noise.

| Config | run 2 | run 3 | run 4 | run 5 | noop |
|---|---|---|---|---|---|
| base (no flags) | 7058 | 5530 | 5684 | 14063 | 1048 |
| `CBM_INCR_INPLACE=1` | 3121 | 3435 | 3156 | 2723 | 893 |
| `CBM_RESIDENT_WORKER=1` | 3150 | 2308 | 2484 | 2905 | 605 |
| `CBM_SEM_PERSIST_CORPUS=1` | 3104 | 2776 | 3091 | 2394 | 1307 |
| all three | 2669 | 2320 | 4935 | 2168 | 654 |

Findings:
- The base row is not comparable: it ran first on a busy machine (earlier quiet-machine round 4 figure was ~2100). Repeat base on a quiet machine before claiming any flag gain.
- No flag shows a gain larger than run-to-run noise (2.2-3.4 s everywhere). The remaining floor is the fixed process cost (~500 ms) plus semantic/preseed/publish buckets listed above; none of the three flags removes those on this repo.
- The semantic memo only hits when no function tokens changed since the previous delta run, so repeated `// tfast<random>` comment edits can hit from run 3 on; effect ~190 ms at best (inside noise here).
- Suites on this commit: `pipeline` 562 passed/1 skipped, `store_pragmas` 14, `importance` 13, `daemon_runtime` 50/1 skipped, `tests/test_resident_worker.py` pass.
- Fixes found by the combined run: memo file now lives next to the live DB (staged runs wrote it next to the discarded stage file); in-place test uses a body-only edit (a new function name makes the planner decline closure repair by design).
- All three flags default off.

## Round 7 quiet-machine result (perf-r7, 2026-12-07)

Edit wall time, ms, one-line `.as` edit, runs 2-5 (`fast`), then no-edit `fast`.
Script: `docs/perf/incremental-profile.sh`, `full fast fast fast fast noop`, one config at a time, order base, inplace, resident, memo, all.
Quiet-machine condition: another lane's compiler jobs held CPU at 25-100% for ~30 min, so the first base run (CPU 21% before, 29% after) was noisy. Inplace, resident, memo and all started at 7-10% CPU. Base was rerun at 13% CPU (row "base, rerun") and is the one to compare against.

| Config | run 2 | run 3 | run 4 | run 5 | noop | CPU before |
|---|---|---|---|---|---|---|
| base, first run (noisy) | 3388 | 3752 | 2172 | 2031 | 507 | 21% |
| base, rerun (quiet) | 2009 | 1986 | 2165 | 1956 | 620 | 13% |
| `CBM_INCR_INPLACE=1` | 1713 | 1595 | 1776 | 1591 | 418 | 10% |
| `CBM_RESIDENT_WORKER=1` | 1989 | 1748 | 1792 | 1870 | 372 | 10% |
| `CBM_SEM_PERSIST_CORPUS=1` | 1807 | 1671 | 1973 | 1633 | 438 | 7% |
| all three | 1487 | 1530 | 1527 | 1837 | 382 | 10% |

Findings:
- On a quiet machine the base edit refresh is ~2.0 s (median 2.0 s). Round 6 base figures (5.5-14 s) were machine noise.
- In-place about -0.3 s (1.6-1.8 s), memo about -0.25 s, resident about -0.15 s, all three about -0.5 s (1.5-1.8 s). All gains are small relative to the ~2 s base and run-to-run spread is ~0.2 s, so only "all three" and in-place are clearly outside noise.
- The <1 s target is still not met by any config. Noop refresh is 0.37-0.62 s.
- All three flags remain default off. No source or build changes in this round (existing `build/c/codebase-memory-mcp.exe`).
