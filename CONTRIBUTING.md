# Contributing

Issues and pull requests are welcome.

## Before you start

- Read `AGENTS.md`: the commands, the rules that are not style preferences, and the traps already
  hit.
- For anything on screen, read `DESIGN.md` and use the helpers in `firmware/main/ui/ui.h` and the
  theme palette, never raw colours.
- New apps: read `docs/APPS.md`. Larger features: open an issue first. The non-goals in the README
  are firm, and attack features are not accepted.

## Making a change

1. `tools/build.sh` must print `BUILD OK` with no new warnings.
2. Flash a real M5StickS3 and run the test suites that touch your change (see `AGENTS.md`). Add or
   extend a suite in `tools/tests/` for new behaviour.
3. For UI changes, attach screenshots (`tools/py shot`) in the day and night themes.
4. Report `stat` before and after: free internal heap (`big=`) must stay above 60 KB.
5. Keep user-facing text plain: no em-dashes.

You do not need the release signing key to contribute: generate your own for local builds (see the
README, "Building from source").
