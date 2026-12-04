# release/

Notes for the releases that were published before the build became automatic.
`0.0.1` and the two `0.0.2` builds are described here; their zips are gone from
the tree because the workflow reproduces them.

Since the CI rework, nothing in this directory is shipped. Every push to `main`
refreshes the rolling prerelease and a `v*` tag cuts a real one; both carry the
same four kexts (see `.github/workflows/build.yml`). The release body is built
from the kext versions plus the `Unreleased` section of `CHANGELOG.md`, so the
place to write "what changed" is the changelog, not a file here.

Build one locally:

```bash
cd wifi && scripts/fetch-firmware.sh && PRODUCT=all ./build.sh
cd ../bluetooth && scripts/fetch-firmware.sh && ./build.sh
```
