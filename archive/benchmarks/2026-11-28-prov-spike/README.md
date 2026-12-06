# Provenance M1 feasibility spike (2026-11-28)

Retired 2026-12-03 without the planned 4a bench runs. The real M1 implementation
replaced the spike and passed bench sitting 1 on air
([`docs/evidence/provenance-bench-results-20261201.md`](../../../docs/evidence/provenance-bench-results-20261201.md)).

* [`ride-results-20261128.md`](ride-results-20261128.md): the one spike ride that
  ran (stock receivers, 8 x 40 s, L15 DUT). Tracked.
* `run-sheets/`: the S-A/S-B/S-C run sheets. Local only (gitignored).
* Code: local tag `archive/prov-spike` (`d2dbdc33`), which also contains the
  merged `wip/prov-spike-a/-b/-c`. The spike's only product fix, the HFXO
  onoff fallback on `-EPERM`, is on master as `6aa05859`.

To run S-A (crypto cost per SoC) later, check out the tag in a fresh worktree
and rebuild with `radiant/spike/prov_crypto/build_spike.ps1`.
