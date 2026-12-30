# Release candidate checklist

**BLOCKED — 0 of 17 mandatory gates verified for this candidate.** No
candidate-bound reports accompany this checklist. Keep a gate BLOCKED until
it can be evaluated. Record an observed regression as FAIL.

## Collect evidence

- [ ] Freeze a clean revision. Record the full SHA, package digest, game version,
      tester, date, machine, driver, settings and reproduction steps in each report.
- [ ] Use disposable saves. Keep logs, captures, before/after save hashes and
      actual versus expected results in a private directory outside the checkout.
- [ ] Run the [Linux verification suite](../../tools/native/README.md#unattended-verification-on-linux)
      from the repository root. Set `VW_GAME_DIR` and `FIXTURES` to the English
      installation and private fixtures including the second encounter.

```bash
export RC_ROOT="$(mktemp -d)"
/usr/bin/python3 -m tools.native.verify "$RC_ROOT/linux" --profile extended --progression \
  --game "${VW_GAME_DIR:?}" --fixtures "${FIXTURES:?}"
```

Require exit zero and both `complete` and `passed` in `linux/summary.json`.
Inspect individual logs. This two-encounter route leaves the stage open.
Neither virtual displays nor Wine nor an emulator clear a physical gate.

## Mandatory gates

The aggregator defines campaign IDs only. These proposed acceptance checks
use one continuing campaign. Record the checkpoint and outcome at each step.

| Gate | Status | Evidence required |
| --- | --- | --- |
| C01 | BLOCKED | Start a new game and reach the first playable battle. Capture the transition. |
| C02 | BLOCKED | Win the opening battle and continue through the difficulty prompt. |
| C03 | BLOCKED | Complete Defeat Hodrick and show the objective and stage exit. |
| C04 | BLOCKED | Travel between maps and enter a town. Verify the destination and party. |
| C05 | BLOCKED | Save manually, restart and compare inventory, units and quest state. |
| C06 | BLOCKED | Reload an autosave and finish the resumed encounter. |
| C07 | BLOCKED | Recruit and deploy a unit. Verify its formation after battle. |
| C08 | BLOCKED | Complete a side quest and verify its reward survives reload. |
| C09 | BLOCKED | Continue through midgame regions. Log major story transitions and saves. |
| C10 | BLOCKED | Enter and finish the final stage. Capture victory and the ending. |
| C11 | BLOCKED | Reload clear data and verify endgame access and Library progress. |
| C12 | BLOCKED | Exercise entitled DLC in game and verify persistence after restart. |
| Linux AMD | BLOCKED | On physical AMD hardware upgrade the packaged build, run combat and reload preserved saves. Attach Vulkan and frame logs. |
| Windows NVIDIA | BLOCKED | On native Windows upgrade, play through combat and reload. Attach driver, presentation and audio observations. |
| Windows Intel | BLOCKED | Repeat on Intel graphics. Capture map and combat rendering, frame times and reload results. |
| Steam Deck OLED | BLOCKED | In Gaming Mode test Steam Input, sound, suspend/resume during play and save reload. |
| Android pre32 | BLOCKED | On a physical device upgrade pre31 to pre32, check saves, background/resume and record sustained combat frame times and thermals. |

## Aggregate and decide

- [ ] Write `$RC_ROOT/evidence.json` as an object keyed by the exact gate names.
      For each reviewed PASS include `status`, full `git_sha`, boolean
      `clean_tree: true` and a nonempty `artifacts` object mapping relative
      paths under `RC_ROOT` to lowercase SHA-256 digests. Use regular files,
      forward slashes and no links. For other results include `status` and
      `reason`. Missing gates and mandatory SKIP become BLOCKED.
- [ ] Write `$RC_ROOT/blockers.json` as a JSON array of all unresolved campaign
      issues. Use `[]` only after confirming none remain.
- [ ] Run the following from the candidate checkout with Python 3.11+.
      `tools/native/rc_evidence.py` provides a library function only.

```bash
python3 - "$RC_ROOT" <<'PY'
import json, subprocess, sys
from pathlib import Path
from tools.native.rc_evidence import aggregate

root = Path(sys.argv[1]).resolve()
def git(*args):
    return subprocess.check_output(["git", *args], text=True).strip()

result = aggregate(
    json.loads((root / "evidence.json").read_text()),
    git_sha=git("rev-parse", "HEAD"),
    clean_tree=not git("status", "--porcelain", "--untracked-files=all"),
    artifact_root=root,
    campaign_blockers=json.loads((root / "blockers.json").read_text()),
)
report = json.dumps(result, indent=2)
(root / "rc-summary.json").write_text(report + "\n")
print(report)
sys.exit(0 if result["release_eligible"] else 1)
PY
```

- [ ] Review the fresh summary and underlying reports together. Missing or
      unreadable evidence and dirty or mismatched revisions block a PASS.
      Unsafe paths, links and digest mismatches fail verification. Hash checks
      cannot establish what a tester observed. Require all 17 PASS, a clean
      candidate, no campaign blockers and `release_eligible` true.
