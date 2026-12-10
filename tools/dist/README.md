# Delivery

`make dist` requires a clean, full-history checkout, Git, Make, tar, gzip, Python 3,
`sha256sum` or `shasum`, and the project's C build and test dependencies.
On Ubuntu install `build-essential pkg-config check libsubunit-dev python3`. On macOS
install the Xcode command-line tools and run `brew install pkg-config check python`.

The command packs the current commit and its ancestry, then extracts that
archive, checks the report and any installed diagram and README validators,
and builds and tests the extracted copy in the release profile. It publishes
the source archive and the platform binary archive with their SHA-256 files
under `dist/` after the checks pass. Set `DIST_ORIGIN_URL` to override the
origin URL embedded in the delivery clone (BR-003, BR-005, BR-007, BR-024).

## Release checklist

1. Confirm the D1 tickets are closed, CI is green on `main`, staff answers are
   recorded (BR-023), the report was rebuilt and reviewed, and the reference
   stress results are committed.
2. Create an annotated tag on the release commit on `main`, for example
   `git tag -a d1 -m "First delivery"`, and push that tag.
3. On Linux x86_64, check out the tag and run `make dist`. Keep the source archive
   and Linux binary archive with their checksum files.
4. On macOS, check out the same tag and run `make dist`. Keep the macOS binary
   archive and its checksum file.
5. In `dist/`, verify each checksum with `sha256sum -c FILE.sha256` on Linux or
   `shasum -a 256 -c FILE.sha256` on macOS.
6. Upload the verified Linux-built source archive to Campus ITBA before the
   deadline (BR-008).
7. Publish the GitHub Release with that same source archive, the two platform
   binary archives, the checksum files, and `docs/report/report.pdf`. Record the
   commit, the source SHA-256, the binary platforms and the verification command
   in the release notes.
8. Download the published assets and verify their checksums. Confirm that the
   source archive attached to the Release and the one uploaded to Campus ITBA
   have the same SHA-256.
