# OrbisCast Agent Guide

`orbiscast` (`OrbisCast`) is a public C11 on-console broadcaster for jailbroken PlayStation 4 systems. It captures hardware-encoded H.264 video and audio on the console and broadcasts directly over RTMP or HTTP.

## Invariants

- Run `mise run gate` before every push. `hk.pkl` wires the same gate into `pre-push`.
- Use Conventional Commits. Do not add agent co-author trailers or agent names to commits or branches.
- Keep domain terms in `GLOSSARY.md` and durable architecture decisions in `docs/adr/NNNN-slug.md`.
- `src/platform/ps4`, `src/common` and `web/viewer` started as PBS-Payload code and are now ordinary source: edit them directly. Never patch source text at build time ([ADR 0004](docs/adr/0004-ps4-daemon-source.md)).
- Put host-testable logic in `src/` and host tests in `tests/`. Keep console-only integration behind narrow boundaries.
- This repository is a public record. Use placeholders such as `<PS4_IP>` and `<STREAM_KEY>`; never commit personal paths, addresses, account identifiers, or stream keys.
- Track future work in GitHub Issues, not permanent plan files. Use `.scratch/` only for temporary local artifacts.

## Verification

```sh
mise run gate
```

The gate compiles and runs C11 host tests, runs `ps5/capture.c` against a fake Avcap2 (`tests/test_ps5_capture.c`), runs the PS4 capture lifecycle against a simulated `SceRemotePlay` (`tests/test_ps4_lifecycle.c`, [ADR 0005](docs/adr/0005-worker-owns-capture.md)), checks C syntax and formatting invariants, and validates the agent-entrypoint layout.

## Testing on a console

A reboot loses the jailbreak. Never do anything that could force one.

- Never open an empty connection to GoldHEN BinLoader (`9090`), including port checks; it exits on a 0-byte connection. Only connect to send a payload.
- Never kill or signal the daemon; it shares a process with BinLoader. Replace it by sending a new ELF ([ADR 0006](docs/adr/0006-replace-running-daemon.md)).
- Check that Remote Play still connects before and after any change that touches capture, Avcap or `SceRemotePlay`.
