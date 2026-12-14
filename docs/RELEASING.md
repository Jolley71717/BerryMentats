# Releasing

How a version of the plugin reaches players. The maintainer's rules are in AGENTS.md ("Releases"): a pre-release first,
the zip's DLL tested in the game, then the release, then Nexus. Release notes go to the maintainer before anything is
published, and hold no issue-tracker ids or internal tooling.

## 1. Pick the commit

Set `set_version` in `xmake.lua` to the version (0.1.0) in a pull request, and merge it. The commit to package is on
`main`.

## 2. Package the release candidate

`package.yml` builds that commit on GitHub, runs the unit tests and zips the plugin. Only the repository owner can start
it, and only from `main`:

```bat
gh workflow run package.yml -f ref=<commit on main> -f label=rc1
gh run list --workflow package.yml
gh run download <run id> -n BerryMentats-0.1.0-rc1-<short sha> -D dist\out
```

`dist\out` then holds `BerryMentats-0.1.0.zip` (`F4SE/Plugins/BerryMentats.dll`, `LICENSE`, `EXCEPTIONS`), the `.pdb`
beside it, and a `.sha256` file for the zip and the DLL. The zip carries no ini: the plugin's settings file is
optional and the player makes it (README).

## 3. The pre-release

```bat
git tag v0.1.0-rc1 <commit>
git push origin v0.1.0-rc1
gh release create v0.1.0-rc1 --prerelease --title "0.1.0-rc1" --notes-file <notes> dist\out\BerryMentats-0.1.0.zip dist\out\BerryMentats-0.1.0.pdb
```

Test the rc's zip: the DLL from that zip is the one tested in the game, never a rebuild. Check its sha256 against the
`.sha256` file.

## 4. The release

When the rc passes, the same zip becomes the release: tag the same commit `v0.1.0` and create the GitHub release with
the same `BerryMentats-0.1.0.zip` (and the .pdb), not a new build.

```bat
git tag v0.1.0 <commit>
git push origin v0.1.0
gh release create v0.1.0 --title "0.1.0" --notes-file <notes> dist\out\BerryMentats-0.1.0.zip dist\out\BerryMentats-0.1.0.pdb
```

## 5. Nexus

Nexus uploads go only through `nexus-upload.yml`, right after the GitHub release, never by hand in the browser (except
the first file, below). It takes `BerryMentats-X.Y.Z.zip` from the GitHub release, checks it holds
`F4SE/Plugins/BerryMentats.dll`, checks that the secret `NEXUSMODS_API_KEY` is set and that Nexus accepts it, and
uploads the zip as the main file's new version. The changelog is `dist/NEXUS-X.Y.Z.txt` on `main` (or at the tag): one
line per entry.

```bat
gh workflow run nexus-upload.yml -f tag=v0.1.0 -f check_only=true
gh workflow run nexus-upload.yml -f tag=v0.1.0
```

`check_only=true` tests the zip and the API key and uploads nothing. A release candidate never goes to Nexus.

### The first file

The upload action can only add a version to a file that already exists on Nexus. Once, by hand: create the mod's page,
upload the first zip on its Files page, then set two repository variables (Settings > Secrets and variables > Actions >
Variables):

- `NEXUS_FILE_ID`: the file's API file ID (the Files tab, Advanced).
- `NEXUS_MOD_ID`: the mod's unique API ID.

Until both are set, `nexus-upload.yml` fails with a message that says so (`check_only=true` still works without them).
The API key lives only in the repository secret `NEXUSMODS_API_KEY`, which the maintainer sets: nobody else reads,
prints or asks for it.
