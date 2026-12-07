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
| Round 6b (resident worker, `CBM_RESIDENT_WORKER=1`, opt-in) | ~60-130 saved per refresh; below run-to-run noise, see "Round 6b" |
| No-edit `fast` call | ~925 |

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
4. Staging copy of an 87 MB db (~100 ms clone + seal 139): in-place delta in
   the live WAL db under one transaction would drop clone, seal, rename.
5. Coverage shadow rebuild still runs when zero failures (fingerprint key not
   stored in that case).
6. Importance query plan not measured after R4b; check `written`/`symbols`.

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
