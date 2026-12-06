# Documentation

For players:

- [KNOWN_ISSUES.md](KNOWN_ISSUES.md): what is known not to work yet
- [TROUBLESHOOTING.md](TROUBLESHOOTING.md): first steps when the game does not start or misbehaves
- [MODS.md](MODS.md): loose-file mods, Switch romfs/CPK mods, and XML code patches (the shadPS4/GoldHEN format)
- [MODDING_GUIDE.md](MODDING_GUIDE.md): step-by-step guide & CLI tools for importing Switch mods and creating new mods
- [LANGUAGE_MODS.md](LANGUAGE_MODS.md): other languages from Switch text files or JSON translations (experimental)

For contributors:

- [../CONTRIBUTING.md](../CONTRIBUTING.md): rules, tests and what a pull request needs
- [RELEASING.md](RELEASING.md): automatic builds, branch protection and releases
- [dev/](dev/): developer notes
  - [dev/ROADMAP.md](dev/ROADMAP.md): planned enhancements and the order they come in
  - [dev/NATIVE_RENDERER.md](dev/NATIVE_RENDERER.md): the renderer (experimental): how it works, how to work on it, what is left (read first for graphics work)
  - [../tools/native/README.md](../tools/native/README.md): the renderer's tools: build, checks, picture comparisons, shader dumps
  - [dev/HANDOFF.md](dev/HANDOFF.md): where the rest of the work stands
  - [dev/unicorn/HANDOFF.md](dev/unicorn/HANDOFF.md): how the port was made: imports, render size, performance history
  - [dev/unicorn/NATIVE_SETTINGS.md](dev/unicorn/NATIVE_SETTINGS.md): the PC rows in the game's Options screen: how they are added
  - [dev/PUBLIC_RELEASE_REVIEW.md](dev/PUBLIC_RELEASE_REVIEW.md): the 2026-10-18 release review
  - [../tools/re/README.md](../tools/re/README.md): the Ghidra workspace and scripts
