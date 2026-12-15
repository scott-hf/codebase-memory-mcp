# AngelScript (.as) to C++ binding: scope and status

AngelScript is parsed with the forked grammar (`internal/cbm/vendored/grammars/angelscript`) and extracted
by the C++ extractors (`cbm.c` remaps `CBM_LANG_ANGELSCRIPT` to `CBM_LANG_CPP` after the grammar is chosen).
`.as` is judged as AngelScript for the cross-language veto even when `.codebase-memory.json` maps `.as` to `c++`.

## Done

| Capability | Where |
|---|---|
| Forked AngelScript grammar, `.as` language wiring; the decorator mask (Option A) is retired | `31df22e2`, `3e406ddc`; PrjCruise: 371 `.as` files, 0 parse_partial |
| UE decorators as properties | `ue_decorator` is a sibling that precedes the declaration it decorates (class/struct/enum, method, field). `cpp_decorator_types` (lang_specs.c) makes `extract_decorators` collect it into `decorators`. Downstream for free: node property `decorators`, `decorator_words` tokens (`BlueprintCallable`, `EditAnywhere`, ...) from pass_enrichment, and a DECORATES edge to a synthetic `Decorator` node (`UFUNCTION`, `UPROPERTY`, ...). |
| AS class to C++ base INHERITS | `cbm_c_build_cross_registry` registers AS defs; base resolved through the project registry (`02896953`). |
| AS implicit-this call into an inherited C++ base method | c_lsp `c_resolve_name` walks bases (`f2a72ae5`). |
| Engine-synthesized `Subsystem::Get()` receivers are typed | `5ff110d7`. |
| No bare-name AS to C++ guesses | `cbm_registry_name_guess_vetoed_call` (`02896953`, refined `567ba866`, `3d91b897`, `eccba7fa`, `87ef8b61`, `3b102e1f`). |
| C++ `UFUNCTION` macros extracted as decorators, prototypes get Method defs, the `.cpp` definition inherits the mark by `Class.Method` | `567ba866`, `3d91b897`. The registry keeps a `reflected` set; an AS to C++ name guess is allowed only for a reflected target (unique bare callee, or a qualifier that is the owning class). |
| Builtin-container receivers (`TArray.Num`) never bind to a project method | c_lsp strategy `lsp_builtin_receiver` (`8c6bffc3`). |
| AngelScript suffix_match answers below 0.1 confidence or over 2+ same-named members are dropped | `b57f11b3`, `7b606fbe`. |

## Measured precision (PrjCruise, 2026-12-14, WI-2225)

Exe `build/c/codebase-memory-mcp.exe` (HEAD `dc97e8e4`). Input: PrjCruise `Script/` + `Source/` + `Plugins/` C++ and `.as`
sources only (617 files, no `.codebase-memory.json`, no engine). Indexing `Script/` alone yields no AS to C++ edge,
because no C++ is indexed. Population is every AS to C++ edge (fewer than 200 CALLS, so no sample). Each edge was labelled
by reading the AS call site and the C++ header (UFUNCTION on the class or a C++ base). Labels: `as_precision.2026-12-14.csv`
in the WI-2225 artifact dir. A second, independently written labeller (receiver declaration, AS override check along the
AS class chain, UFUNCTION in the first C++ class) agrees on all 82 edges and flags all 3 mutated negative controls.

| Edge | Edges | Correct | Precision |
|---|---|---|---|
| AS to C++ CALLS | 79 | 79 | 1.00 (rule-of-three bound: at most ~3.8% wrong at 95%) |
| AS to C++ INHERITS | 3 | 3 | 1.00 |

All 79 CALLS bind via `lsp_*` (77 `lsp_base_dispatch`, 1 `lsp_type_dispatch`, 1 `lsp_direct`, confidence 0.95); no registry
name-guess edge exists in this graph. Every target is a `UFUNCTION` member of the receiver's class chain. All targets are
in one C++ plugin (UmgDesignSystem: UDsText, UDsButton, UDsStack, ...).

Recall: 258 AS call sites have a typed receiver reaching a C++ UFUNCTION; 79 bind (0.31).

## Residual causes (unbound, not wrong)

1. Implicit-this field receivers (161 of the 179 misses). `UDsText GoalText;` as a class field, then `GoalText.SetTone(x)`
   in a method, is recorded as `method_not_found` although the field node has `return_type UDsText`. The same call on a
   local (`UDsText T = Cast<UDsText>(...)`) binds. Example: `CruiseGoalPanel.as` `GoalText.SetRoleAndText`.
2. Receivers that are TArray elements (`Bars[i].SetAccent`), or later lines of a chain through a local (15 sites).
3. Parameter receivers (3 sites).
4. By design: engine-typed receivers (the UE engine is not in the index), receivers with no static type (`auto`, call
   chains), and C++ members that are not `UFUNCTION` (AS cannot call them) stay unbound; a wrong edge is worse than none.

## Not done

1. Fix cause 1 above (field receiver lookup in c_lsp for AS classes); it is the one change that moves recall.
2. C++ to AS edges (out of scope for WI-2225).
3. Static library calls `UMyLib::Fn()` bind through `qualified_suffix` only when the qualifier is the owning class; only
   `UDsThemeSubsystem::Get().X` (typed `Get()`) was observed on PrjCruise, so the static-library case is unmeasured.
4. Precision is measured on one project and one C++ plugin; repeat on a project with a larger reflected C++ surface
   before treating 1.00 as general.
