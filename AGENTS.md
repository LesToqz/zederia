# Notes for coding agents

Rules for AI coding agents working on this repository. (Agents that play the instrument through
`zederia-mcp` read [docs/AGENT_GUIDE.md](docs/AGENT_GUIDE.md) instead.)

## Commits

- Commit in steps as the work goes: each logical piece gets its own commit once it builds and its
  tests pass (for example a version bump, then each fix or feature, then the docs), not one large
  commit at the end.
- Every commit should build on its own and keep the tests it touches passing.
- Write messages in the repository's style: a short subject line, then a body that says what
  changed and why.
- Never commit straight to `master`: work on a branch.
- Do not push, tag or publish a release unless asked.
