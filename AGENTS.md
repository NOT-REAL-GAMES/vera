# Agent instructions

Read [HANDOFF.md](HANDOFF.md) first. It holds the project's vision, the state of each related repository, open work and known pitfalls.

Rules that always apply in this repository:

- Sparse RT is the default pipeline: 2x4 ray grid by default, 2x2 as the densest, 5x4 as the fallback when frames exceed 16.67 ms. New lighting features must work with it.
- Renderer performance changes are timed on both an RTX 4080 and a Ryzen integrated GPU before they are called verified. Software Vulkan (lavapipe) is for correctness only.
- The Moana Island dataset and any cache generated from it stay on the owner's machine. Never commit or upload them.
- glTF vendor extensions use the `NRG_` prefix only.
- On a shared checkout, never switch branches or edit in place. Work in a git worktree under `.deps/`.
- Never skip or disable a test to make a run pass. Say plainly what was and was not verified, and on which hardware.

Build and test commands are in [README.md](README.md); headless build notes are in HANDOFF.md.
