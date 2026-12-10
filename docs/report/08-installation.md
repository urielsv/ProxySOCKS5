# 8. Detailed installation guide

The reference platform is Linux x86_64. The project also builds on macOS.
The installation steps and artifact locations below come from the project README.

```{.include section="Building" shift=1}
README.md
```

```{.include section="Build artifacts" shift=1}
README.md
```

For a release archive, verify its adjacent SHA-256 file before extracting it.
From the directory holding the archive and checksum, use
`sha256sum -c ARCHIVE.tar.gz.sha256` on Linux or
`shasum -a 256 -c ARCHIVE.tar.gz.sha256` on macOS. Build and test the extracted
source with `make` and `make test`. For an isolated development setup,
`make lab` starts the Docker Compose lab with mock destinations and a monitor.
