# Builds, branch protection and releases

## Automatic builds

`.github/workflows/build.yml` runs on every pull request and every merge to `main`:

| Job | Runner | Result |
|---|---|---|
| Linux | Ubuntu 22.04, GCC 14 | `Unicorn-Overlord-x86_64.AppImage` (runs on glibc 2.35 and newer: Ubuntu 22.04+, Debian 12+, SteamOS 3.5+) |
| Windows | MSYS2 CLANG64 | `Unicorn-Overlord-PC-windows.zip` (the start program, `_internal/`, licenses and help) |
| Regression | Ubuntu | Save and mod regression suites |
| Prepare draft | Manual version tag dispatch only | Draft waits for Linux, Windows and Regression |

Every run keeps both files as workflow artifacts (Actions tab → the run → Artifacts), so a pull
request can be tested before it is merged. Both packages store their version (`git describe`) in
`VERSION`; `run.py` writes it at the top of every run log.

The Vulkan headers and glslang versions are pinned in the workflow's `env:`
block. The static libraries (FFmpeg, SDL3, ...) are pinned in `packaging/deps.sh`. Both are
cached; changing a pin rebuilds it.

The Linux and Windows jobs run the C++ tests and platform-specific native tests via
`packaging/test-native.sh`, then Python unittest discovery. Linux also runs `build.sh --test`,
whose shader translator test needs `spirv-val` (the `spirv-tools` package). Linux also runs the C runtime
and loader tests. The Vulkan cache test runs with Mesa lavapipe on Linux. Windows builds
it but skips execution because hosted runners have no Vulkan ICD; the other native tests
run on both platforms. No game dump or physical GPU is needed. Report skips separately.

Packaging fails if required dependency notices are missing. `packaging/notices.py` collects
vendored, static-library, Python/Tcl/Tk and installed toolchain notices. When bumping header
dependencies, update `packaging/licenses/` too. Inspect both final archives after dependency
changes. The AppImage contains its notices; the Windows ZIP keeps them beside the executable.

Matching native debug symbols (`*-symbols-<commit>.tar.gz`) and source
(`*-source-<commit>.tar.gz`) stay in CI artifacts. The draft workflow attaches both to the
versioned draft release. They remain available when the maintainer publishes it.
Keep the symbols for each versioned release too: `addr2line -e vwport.debug <module-offset>`
can resolve the native offsets from a crash log. The source archive includes checked-out
submodules and downloaded static dependency archives, with build recipes in the port source.

Locally: `python3 packaging/package.py unicorn` then `bash packaging/linux/appimage.sh "Unicorn Overlord"`
(Linux), or `bash packaging/windows/build.sh unicorn` in MSYS2 CLANG64.

## Branch protection (repository owner, once)

`.github/main-protection.json` is a repository ruleset for the default branch:

- no direct pushes: every change goes through a pull request, admins included
- every change needs a PR and all review threads must be resolved
- `Linux` and `Windows` must pass against an up-to-date base. `Regression` also gates draft creation and is outside the branch ruleset
- no force-push, no deletion

Apply it with the GitHub CLI (needs admin rights on the repository):

```bash
gh api -X POST repos/hachi23/unicorn_overlord_pc/rulesets --input .github/main-protection.json
```

Or in the web interface: Settings → Rules → Rulesets → New ruleset → Import a ruleset, and pick
the file.

The status checks only appear after the workflow has run once, so merge the pull request that
adds the workflow first, then apply the ruleset.

**Single maintainer:** the template requires zero formal approving reviews because the owner
and their connected automation cannot approve their own PRs. It still requires a PR, resolved
threads, current passing builds and no bypass actors. The relevance/correctness review and test
evidence in CONTRIBUTING.md remain required. Once an independent reviewer is available, set
`required_approving_review_count` to 1. The JSON is not active until applied in repository settings.

## Making a release

1. Merge reviewed changes. Check Windows and Linux packages, launcher smoke results, licenses and debug symbols. Both packages must exclude game content.
2. Choose an annotated version tag on the reviewed commit with release notes. Include the Android source revision, experimental status and upgrade instructions. The current pinned APK comes from [pre31](https://github.com/hachi23/unicorn_overlord_pc/commit/78a1d0773a32c045137babb91e08179416cd8dd2). Change the download tag and the reviewed checksums together only after verifying the replacement APK.
3. Run `gh workflow run build.yml --ref vX.Y.Z -f draft=true` with the actual version. The workflow rebuilds the tagged source, checks the tag commit, verifies all three Android assets against the pinned hashes and creates a draft with combined checksums. A normal push or PR runs checks only.
4. Download the draft files, run `sha256sum -c SHA256SUMS`, inspect the notes and test a fresh install and an upgrade. Publish manually after sign-off. Preserve older assets and tags.
