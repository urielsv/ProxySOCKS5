# Report

`make report` renders `docs/report/report.pdf` from the eleven section files and writes `docs/report/report.stamp`. `sh tools/report/check.sh` checks that stamp. It does not need pandoc, Typst or Docker.

The section files are `docs/report/01-contents.md` through `docs/report/11-design.md`. Each one opens with its BR-002 heading. To add a section, change the heading list in `tools/report/build.sh` and the freshness globs stay the same shape. To pull a repository file into a section, use a fenced block with class `include`:

````markdown
```{.include drop-title=true}
docs/rfc/s5mp-v1.md
```
````

`section="Heading"` keeps only that heading's body. `as=text` includes the file as a code block. `shift=N` moves headings by N. The filter rewrites a relative link to the path in monospace and rejects an image that is missing or not a PNG.

## Install

| Host | Recommended | Alternative |
|---|---|---|
| Ubuntu / Debian | `sh tools/report/install-toolchain.sh` (needs `curl`, `xz-utils`, `unzip`) | Docker runner |
| macOS | `sh tools/report/install-toolchain.sh` | `brew install pandoc typst` with `REPORT_RUNNER=path` (versions recorded, warning if not pinned) |

The install script checks the archive against `toolchain.env` and unpacks into `~/.local/share/proxysocks5/report-toolchain/` (or `$XDG_DATA_HOME`). It does not need root. Running it again does nothing when those versions are already installed.

## Runners

`make report` picks `pinned` when that directory exists, otherwise `docker` with the image digest in `toolchain.env`. `REPORT_RUNNER=path` uses whatever `pandoc` and `typst` are on `PATH` and warns when they are not the pinned pair. The PDF is replaced only after a successful render. A second render of the same sources is byte-identical: the creation date is the `date` field of `docs/report/metadata.yaml` at 00:00 UTC.

## Capture the demo

Build the binaries with `make`, then run `sh tools/report/capture-examples.sh`
with Python 3 and curl available. It starts the proxy and a temporary HTTP
server on loopback, so ports 1080, 8080, 8000 and 8001 must be free. The demo
sets its own credentials and produces the nine transcripts under
`docs/report/examples/`. Run `make report` afterward to include the new captures.
