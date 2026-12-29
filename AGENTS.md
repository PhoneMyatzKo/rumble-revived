# Rumble Revived: notes for contributors and coding agents

Read `docs/STATE.md` first, then the findings it names. Downhill Revived (`../downhill-revived`
in the author's workspace, or github.com/skuza-oss/downhill-revived) is the reference project for
the porting approach; read its findings before inventing a solution it already has.

## Rules

- Never commit game data: no disc image, executable, IRX modules, generated asm, extracted
  assets, saves or BIOS. They live in the ignored `disc/`, `asm/`, `assets/` and `build/`.
- Never commit a path of your own machine.
- A name in `config/symbol_addrs.txt` needs evidence (a syscall number, a string, a library
  signature, a call shape) written in the finding that adds it.
- Code adapted from another project keeps its licence notice and must be compatible with
  GPL-3.0-or-later; say where it came from in the finding.
- ps2sdk (Academic Free License) and other projects under GPL-incompatible licences are
  reference only: read them, never copy their code.
- Build with `tools/build_probe.py`, not ad-hoc shell globs of `ls` output.
- A lane's plan and results are a finding in `docs/findings/` (`NNN-short-name.md`, with a
  `Status:` line: `in progress`, `current` or `superseded by NNN`).

## Tools

All Python runs from the project's venv (`.venv/Scripts/python` on Windows, `.venv/bin/python`
elsewhere): Python 3.12 and `requirements.txt`.
