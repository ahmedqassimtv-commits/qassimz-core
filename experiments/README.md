# Experiments

Exploratory work lives here, outside the CI and test gates (see `docs/MUSE_STANDING_RULES.md` section 9).

## Rules

1. **Tests ship with the change.** Product behaviour always carries its tests in the same PR; never park tests here.
2. **Exploratory work only.** Spikes, benchmark harnesses, measurements, and prototypes whose job is to answer a question rather than hold behaviour.
3. **No promotion without a test.** Moving an experiment into the gated tree requires product code with its own tests in a normal PR, and deleting the experiment in that same PR.
4. **Never weakens a gate.** Nothing here changes any count in `.github/scripts/expected_counts.json` or weakens any CI check.

## Gate status

- **Not built** by any CI preset.
- **Not run** by any gated `ctest` preset.
- **Not counted** by `.github/scripts/expected_counts.json`.
- If an experiment must compile, it gets its own `CMakeLists.txt` inside its own subdirectory and an opt-in preset that CI never references.

## Subdirectory layout

Each experiment gets its own subdirectory with its own `README.md` naming:

- the question being answered,
- the date it was started, and
- the commit SHA it was written against.

Delete the experiment subdirectory as soon as the question is answered or the work is promoted into the gated tree.
