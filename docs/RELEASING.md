# Releasing

How a version of the plugin reaches players. The maintainer's rules are in AGENTS.md ("Releases"): a pre-release first,
the zips' DLLs tested in their games, then the release, then Nexus. Release notes go to the maintainer before anything
is published, and hold no issue-tracker ids or internal tooling.

One version is one GitHub release with two zips, from 0.2.0 on, and each game has a Nexus page of its own:

| Game | Zip | Nexus page | Changelog |
|---|---|---|---|
| Fallout 4 | `BerryMentats-X.Y.Z.zip` | Berry Mentats | `dist/NEXUS-X.Y.Z.txt` |
| Skyrim Special Edition | `BerryMentats-Skyrim-X.Y.Z.zip` | Berry Mentats - Skyrim | `dist/NEXUS-SKYRIM-X.Y.Z.txt` |

## 1. Pick the commit

Set `set_version` in `xmake.lua` to the version (0.2.0) in a pull request, and merge it. The commit to package is on
`main`.

## 2. Package the release candidate

`package.yml` builds that commit on GitHub for both games, runs each game's unit tests and zips each plugin. Only the
repository owner can start it, and only from `main`:

```bat
gh workflow run package.yml -f ref=<commit on main> -f label=rc1
gh run list --workflow package.yml
gh run download <run id> -n BerryMentats-0.2.0-rc1-<short sha> -D dist\out
```

`dist\out` then holds, for each game, the zip, the `.pdb` beside it and a `.sha256` file for the zip and the DLL:

- `BerryMentats-0.2.0.zip`, with `F4SE/Plugins/BerryMentats.dll`
- `BerryMentats-Skyrim-0.2.0.zip`, with `SKSE/Plugins/BerryMentats.dll`

Each zip also holds `LICENSE`, `EXCEPTIONS`, and the licenses of the decoder built into the DLL, `LICENSE-Zydis` and
`LICENSE-Zycore` (copied from `lib/zydis`).

Both DLLs have the same name, so go by the zip they came from. The zips carry no ini: the plugin's settings file is
optional and the player makes it (README).

## 3. The pre-release

```bat
git tag v0.2.0-rc1 <commit>
git push origin v0.2.0-rc1
gh release create v0.2.0-rc1 --prerelease --title "0.2.0-rc1" --notes-file <notes> dist\out\BerryMentats-0.2.0.zip dist\out\BerryMentats-0.2.0.pdb dist\out\BerryMentats-Skyrim-0.2.0.zip dist\out\BerryMentats-Skyrim-0.2.0.pdb
```

Test the rc's zips, each in its game: the DLL from that zip is the one tested, never a rebuild. Check its sha256
against the zip's `.sha256` file.

## 4. The release

When the rc passes, the same zips become the release: tag the same commit `v0.2.0` and create the GitHub release with
the same two zips (and their .pdb files), not a new build.

```bat
git tag v0.2.0 <commit>
git push origin v0.2.0
gh release create v0.2.0 --title "0.2.0" --notes-file <notes> dist\out\BerryMentats-0.2.0.zip dist\out\BerryMentats-0.2.0.pdb dist\out\BerryMentats-Skyrim-0.2.0.zip dist\out\BerryMentats-Skyrim-0.2.0.pdb
```

## 5. Nexus

Nexus uploads go only through `nexus-upload.yml`, right after the GitHub release, never by hand in the browser (except
each page's first file, below). One run uploads one game's zip: `game` is `fallout4` (the default) or `skyrim`. It
takes that game's zip from the GitHub release, checks it holds the DLL in that game's folder and the license files,
checks that the secret `NEXUSMODS_API_KEY` is set and that Nexus accepts it, and uploads the zip as the main file's new
version on that game's page. The changelog is the game's file in `dist` (the table above) on `main` (or at the tag):
one line per entry.

```bat
gh workflow run nexus-upload.yml -f tag=v0.2.0 -f check_only=true
gh workflow run nexus-upload.yml -f tag=v0.2.0
gh workflow run nexus-upload.yml -f tag=v0.2.0 -f game=skyrim -f check_only=true
```

`check_only=true` tests the zip and the API key and uploads nothing. A release candidate never goes to Nexus. The
Skyrim page's first file is 0.2.0 itself, uploaded by hand (below), so its first upload by the workflow is the version
after it, with `-f game=skyrim` and without `check_only`.

### The first file

The upload action can only add a version to a file that already exists on Nexus. Once for each page, by hand: create the
mod's page, upload the first zip (the GitHub release's own) on its Files page, then set that game's two repository
variables (Settings > Secrets and variables > Actions > Variables):

| | Fallout 4 | Skyrim |
|---|---|---|
| The file's API file ID (the Files tab, Advanced) | `NEXUS_FILE_ID` | `NEXUS_SKYRIM_FILE_ID` |
| The mod's unique API ID | `NEXUS_MOD_ID` | `NEXUS_SKYRIM_MOD_ID` |

Until a game's two are set, `nexus-upload.yml` fails for that game with a message that says so (`check_only=true` still
works without them). It also fails when both games' variables hold the same ID. The API key lives only in the repository
secret `NEXUSMODS_API_KEY`, which the maintainer sets, and serves both pages: nobody else reads, prints or asks for it.
