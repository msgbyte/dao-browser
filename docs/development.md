# Development Guide

This document describes how to build Dao Browser from source.

## Desktop releases and automatic updates

On a configured macOS signing host with the Windows cross toolchain ready:

```bash
npm run release -- --dry-run
npm run release          # One version, immutable R2 artifacts, then staged website feeds
npm run release:mac      # Mac DMG only
npm run release:windows  # Attach Windows EXE to an existing desktop tag
```

The combined command uses normal import, preserves each platform's build cache,
and completes both packages before uploading. It signs the Windows JSON payload
with the existing Sparkle keychain key, uploads immutable installers, checksums,
versioned Windows metadata and Mac deltas, and stages the exact signed envelope
in `website/public/windows-update.json`. Uploading artifacts does not advance an
update feed. Existing artifacts are checked with HEAD for uncompressed size when
provided and skipped on retry; local Windows signatures/checksums are verified.
The website metadata points both platforms
to R2. A pushed desktop tag archives available Mac and Windows installers on
GitHub after verifying the signed Windows metadata. The `.sha256` and
`.update.json` files stay in R2 and are not attached to GitHub Releases;
a genuine HTTP 404 for Windows metadata permits older Mac-only tags.
Commit/push remain manual; pushing website metadata to main triggers deployment.
New Windows clients read `https://dao.msgbyte.com/windows-update.json` while
installers stay on R2. The website feed has explicit browser/CDN `no-store` headers.

The workflow validates the staged signature, immutable manifest, and installer
availability/size before deploying the website. It deploys the static website to
Cloudflare Pages using a Pages-scoped token, does not write to R2, and needs no
R2 credentials or Sparkle private key: the feed is signed locally.
The legacy R2 update feed is no longer synchronized; clients using that address
need a manual upgrade to receive future updates from the website.

```bash
npm run release:check-windows-update  # Validate staged metadata; no writes
```

Restoring an older valid signed feed is allowed; clients still reject installation
downgrades. Do not publish concurrently from another workflow or signing host.

### Switch website downloads to a previous release

```bash
npm run release:rollback              # Select a release and commit locally
npm run release:rollback -- --dry-run  # Preview an interactive selection
```

The rollback command lists distinct releases from the local Git history of
`website/public/info.json`; use a full checkout. It restores the selected file
exactly, including its release date, Chromium version, platform availability,
and per-platform download versions. Release tags are not used because they can
precede their website metadata commit. Use Up/Down to choose a version and Enter
to confirm; Escape or Ctrl+C cancels. Pass `--version` to select without a
terminal. Dry runs work offline and
leave files and Git history unchanged.

The matching Windows manifest is read from its immutable R2 `.update.json`,
using the actual Windows platform version in the selected snapshot. Its signature,
version, original bytes, and installer availability/size are checked before edits.
Versions without a supported Windows installer or signed manifest are rejected.

Run from a clean `main` checkout. Local commits may be ahead of, behind, or
diverged from the remote; no remote configuration or synchronization is required.
Every selected installer must pass an HTTPS HEAD availability check. The command
commits only `info.json` and `windows-update.json` locally. It never reads or
writes Git remotes. A rejected commit restores local metadata; the committed
parent, file list, and snapshot are checked before reporting success.
Push manually when ready to trigger **Deploy Website to Cloudflare Pages**, then check
that workflow and the public download page before considering the change live.
Selecting matching downloads and a matching feed does nothing; a changed feed
is restored even when the download version is already selected.

After manual push and deployment, this changes website downloads and Windows
update offers. It does not change `dao.json`, Mac
`appcast.xml`, GitHub Releases, binaries, tags, or changelogs, and does not downgrade
installed browsers or recall cached updates. Mac automatic updates remain
independent. Subsequent normal releases increase the application version from `dao.json`.

### Recover interrupted desktop publication

If immutable artifact upload has started, local metadata
rolls back and recovery adds `--skip-build` while keeping the original bump.
Preflight blocks rebuilding an already public candidate; preserve its `dist/`
files so a retry uses identical bytes.

Release failures restore local metadata, including the website Windows feed,
without overwriting concurrent edits. The release command never publishes a latest
feed directly. Follow the reported retry command, retaining the original `dist/`
files; after automatic metadata rollback, keep the original version bump and add
`--skip-build` when uploads may exist.
Different reported artifact sizes are rejected; a missing Content-Length is
accepted, and same-size content changes are not detected by HEAD. Network
failures include the request method, URL, and underlying error. Do not run simultaneous
publishers; object storage does not provide a transaction across uploads.
Combined `--skip-build` requires both
installers, the Windows checksum and signed metadata. Mac notarization recovery
uses `release:mac -- --resume-from-staple`.

Windows checks daily and downloads verified updates in the background. Apply
from Settings About or the sidebar. Cancelling browser shutdown cancels that
install attempt. Only registered per-user x64 installations with default user
data participate; development/component, portable, machine-wide and private-only
sessions do not. Updates preserve the registered directory and browsing data,
then restore normal sessions. The feed signature is separate from Windows
Authenticode signing; the EXE remains unsigned. Older builds without the updater
need one manual install of a build containing it.

For local verification, run focused release/installer/WebUI tests and use only
`npm run rebuild` for native compilation. Windows cross compilation does not
prove runtime behavior: validate install, same-Chromium-version upgrade, cancelled
shutdown, other running profiles, non-ASCII paths and relaunch on disposable
Windows before shipping. See [release signing](release-signing.md).
The `dao_updater_unittests` target covers shared signature/file validation and,
on Windows, mock-time scheduling, URL-loader failures, download integrity and
commit/exit coordination. Build it through `npm run rebuild` with the relevant
platform, then run its executable with
`--gtest_filter="DaoUpdateManifestTest.*:DaoUpdateWinUtilTest.*:DaoWindowsUpdaterTest.*"`.
These unit tests do not modify an installed browser; the complete registered
installation and restart flow still needs disposable-Windows acceptance.

### Clean up old R2 release artifacts

```bash
npm run upload:cleanup -- --dry-run  # Preview selected deletions
npm run upload:cleanup              # Select and confirm deletions
```

Set `R2_BUCKET`, `CLOUDFLARE_ACCOUNT_ID`, and `CLOUDFLARE_API_TOKEN`, and install
Wrangler before running either command. Both require an interactive terminal
and read the real bucket. Use `--prefix` to restrict the scanned object keys.
By default, `--keep 2` protects the latest two versions independently for Mac
DMGs, Sparkle delta target builds, and Windows x64 releases. Windows installers,
their `.exe.sha256` checksums, and versioned `.update.json` manifests share the
same protected version set. Cleanup skips debug installers and unversioned
update feeds.

The picker lists one row per release version, oldest first. Press Space to
select all eligible Mac and Windows installers for that version within the
scanned prefix. Each row includes the matching Sparkle deltas (paired with Mac
releases by release order) and each Windows installer's checksum and manifest
from the same directory. Unmatched deltas and Windows metadata remain
individually selectable below the releases.

The row size and selection totals include all associated files. A `≥` marks a
lower bound when some sizes are unknown. Review the full file list before
confirming. `--dry-run` prints the selected keys without deleting any objects.

## Prerequisites

- macOS arm64 with Xcode and Command Line Tools, or Windows x64 with the
  Visual Studio C++ toolchain described below
- [depot_tools](https://commondatastorage.googleapis.com/chrome-infra-docs/flat/depot_tools/docs/html/depot_tools_tutorial.html#_setting_up) installed and in `PATH`
- Node.js >= 22.19.0
- At least 200 GB free disk space for Chromium source + a component build;
  additional build configurations require more space

### Windows x64 development

Use a native Windows checkout on a local disk. Node.js is managed by
[nvm-windows](https://github.com/coreybutler/nvm-windows); this environment uses
Node.js 22.23.3. Use `npm.cmd` in PowerShell if its execution policy blocks
`npm.ps1`. The CLI selects `win/x64` on Windows and keeps `dao.json`'s macOS
release metadata unchanged. Windows arm64 targets are not supported. macOS can
cross-compile Windows x64 as described below. On macOS, the configured arm64
target is retained even when Node runs as x64 under Rosetta.

The previously prepared machine retains these installation paths. It has not
been prepared or verified again for Chromium 156:

| Component | Path / version |
| --- | --- |
| nvm-windows | `D:\software\nvm` |
| Active Node.js link | `D:\software\nodejs` |
| depot_tools | `D:\software\depot_tools` |
| Visual Studio 2022 Community | `D:\Microsoft Visual Studio\2022\Community`, 17.14 |
| MSVC | v143, 14.44; x64/x86 C++ tools and ATL/MFC |
| Windows SDK and Debugging Tools | `C:\Program Files (x86)\Windows Kits\10`, 10.0.26100.7705 |

Chromium 156.0.8078.129 documents Visual Studio 2026 (>=18.0.0), Windows SDK
10.0.28000.2270 (installed under `10.0.28000.0`), and SDK Debugging Tools
10.0.26100.3323 or newer. Install the C++ desktop workload and ATL/MFC components;
the recorded VS2022/26100 SDK installation above is not ready for this pin.
Set `DEPOT_TOOLS_WIN_TOOLCHAIN=0`, set `vs2026_install` to the actual Visual Studio
2026 installation, and place depot_tools on `PATH`. Restart the terminal after
changing environment variables. If Google downloads require a proxy, set
`HTTP_PROXY` and `HTTPS_PROXY` to the local proxy that is actually running;
proxy addresses are machine-specific and are not part of the project config.
Check the [pinned Chromium Windows instructions](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.129/docs/windows_build_instructions.md)
and `build/vs_toolchain.py` when upgrading the Chromium pin.

```powershell
nvm use 22.23.3
node --version
npm.cmd ci
npm.cmd run setup
npm.cmd run rebuild
npm.cmd run start:debug
```

`setup` resumes an existing checkout with `gclient sync`; keep partial downloads
when retrying. Source and build output remain in `engine/`. Compilation
confirmation must use `npm run rebuild`, which imports tracked changes before
building `engine/src/out/dao-debug/dao.exe`.

If LLVM reports `out of memory`, reduce parallelism while retaining the same
build configuration and incremental cache:

```powershell
npm.cmd run rebuild -- -- -j 6
```

Both `--` separators are intentional: the second forwards `-j 6` through the
nested `build:debug` npm script. Reduce the job count further when other
memory-heavy applications are running.

If Siso itself consumes excessive memory while loading the build graph, set a
[Go runtime soft memory limit](https://pkg.go.dev/runtime#hdr-Environment_Variables)
in the current PowerShell session before resuming:

```powershell
$env:GOMEMLIMIT = "4GiB"
npm.cmd run rebuild -- -- -j 2
```

This setting encourages Go to reclaim memory earlier. It is not a hard process
limit and does not limit compiler memory, so retain a suitable job count and
monitor available memory. It does not change GN arguments or invalidate the
build cache. The environment setting lasts for the current shell and its child
processes; remove it with `Remove-Item Env:GOMEMLIMIT` when no longer needed.

On Windows, also check **Committed** memory in Task Manager. Allocations can
fail even with available physical RAM when the system commit limit is reached.
That limit depends on RAM and paging files; automatic page-file growth requires
free space on the page-file drive. If other memory-heavy applications must stay
open, lower build concurrency and check the paging configuration before
retrying. Paging changes require administrator rights and may take effect only
after a restart. See Microsoft's [page-file guidance](https://learn.microsoft.com/en-us/troubleshoot/windows-client/performance/introduction-to-the-page-file).

The launch command uses `%LOCALAPPDATA%\Dao Debug\User Data` for development
and `%LOCALAPPDATA%\Dao\User Data` for release, separate from installed Chrome.
`start:debug:view` also enables Chromium UI devtools. `start:little`,
`start:debug:clean` and Apple signing remain macOS workflows. Windows packaging
and publishing use the unsigned Chromium installer described below.
Windows build and release commands handle Ctrl+C by stopping the owned process
tree through `taskkill /PID ... /T /F`, then waiting for cleanup. Repeated Ctrl+C
does not bypass cleanup. Other terminals' build jobs remain independent.
If cleanup fails or times out, the command reports uncertain termination.
The build command exits with status 130 for SIGINT or 143 for SIGTERM after
successful cancellation; cleanup failures exit with status 1.
The Windows port does not yet provide MCP transport, macOS sharing,
AppKit tab tear-off detection, ImageIO thumbnails, or Sparkle updates.

### Cross-compiling the complete Windows installer on macOS

The CLI can build the Windows x64 browser, native WebView2 host, and unsigned
NSIS installer on an Apple Silicon or Intel Mac. It uses Chromium's bundled
Clang/lld/resource compiler and its hermetic MSVC/Windows SDK archive. Compilation
and packaging run on the Mac; no Windows VM, Wine, or remote builder is used.
See the [upstream cross-compilation instructions](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.129/docs/win_cross.md).

**Prepare the SDK on the Mac.** With the Chromium checkout already present,
install the native extraction/packaging tools and run (for a fresh checkout,
run `npm run download` first):

```bash
brew install msitools sevenzip makensis
npx tsx scripts/cli.ts windows-toolchain setup --accept-license
npm run download -- --platform windows
```

The first setup accepts the Microsoft Visual Studio Build Tools and Windows SDK
licenses, downloads their public packages, and creates a local Chromium-compatible
SDK archive. A Windows machine, Wine, and a VM are not required. The downloader
from [msvc-wine](https://github.com/mstorsjo/msvc-wine) is pinned by commit and
SHA-256; only its package download/extraction code runs. Microsoft's Visual Studio
2026 (18.10.3) manifest is also pinned by SHA-256 and supplies the compile SDK
`10.0.28000.0`; the manifest and verified payloads are cached under
`.dao/windows-sdk/`.
The standalone SDK 10.0.26100.7705 bundle supplies the debugging tools omitted by
Visual Studio's SDK component and meets Chromium 156's debugging-tools minimum.
It is pinned separately from the compile SDK. Setup verifies its SHA-256 and
payload hashes, then packages the x86/x64/ARM64 headers, libraries, ATL, DIA,
runtimes, and environment files using Chromium's content-hash format.
Chromium's own installer verifies and
installs that archive. SDK setup does not require the cross resource compiler;
the following download command fetches those Chromium host tools. The output
target remains Windows x64; Chromium also loads the ARM64 toolchain environment
when generating its build graph on Apple Silicon.

Compatible archive configurations remain supported and are reused without public
downloads. Older 26100 compile SDK archives must be prepared again for this pin.
The Google-hosted SDK archive is not public. To use a compatible private
archive instead, optionally export one from a Windows installation using:

```powershell
npx.cmd tsx scripts/cli.ts windows-toolchain export --sdk-version 10.0.28000.0 --output C:\dao-sdk-export
```

The exporter delegates to depot_tools' `package_from_installed.py` and requires
an empty destination. The explicit SDK version avoids a depot_tools default that
may lag the Chromium pin. For Chromium 156.0.8078.129, its hermetic toolchain expects
Visual Studio 2026 and Windows SDK 10.0.28000.0. Install the C++ desktop workload,
ATL/MFC, ARM64 tools and SDK Debugging Tools required by that upstream packager.
The existing native VS2022 development environment is not a compatible archive
for this hermetic configuration. No application binaries are compiled during
SDK export. Copy the resulting `<hash>.zip` to a private directory on the Mac;
the hash is the ten-character archive filename without `.zip`.

Use a case-insensitive macOS volume for the checkout, depot_tools and its SDK cache. Keep the
normal macOS build prerequisites and allow extra space for a separate Windows
build. Install the native [NSIS compiler](https://formulae.brew.sh/formula/makensis),
configure the archive, and sync the Windows dependencies:

```bash
brew install makensis
npx tsx scripts/cli.ts windows-toolchain configure \
  --base-url "$HOME/dao-sdk" --hash <hash>
npm run download -- --platform windows
npx tsx scripts/cli.ts windows-toolchain setup
```

`--base-url` also accepts a private HTTP(S) directory URL containing the archive.
Configuration is stored in ignored `.dao/windows-toolchain.json`; SDK contents
are managed by Chromium/depot_tools. Standard
`DEPOT_TOOLS_WIN_TOOLCHAIN_BASE_URL` and `GYP_MSVS_HASH_<upstream-hash>` overrides
are also supported. The CLI selects `DEPOT_TOOLS_WIN_TOOLCHAIN=1` for cross
builds even if the native Windows environment used `0`. Existing configuration is
retained: repeating `setup --accept-license` does not regenerate an older archive.
For a previously generated public archive, run
`python3 scripts/bootstrap-windows-toolchain.py --root . --vs-version 2026 --sdk-version 10.0.28000.0 --accept-license`,
then use the resulting `.dao/windows-sdk/bootstrap.json` `baseUrl` and `hash` with
`windows-toolchain configure` before repeating setup. For a private archive,
export and configure a compatible replacement. Keep the old archive until the
replacement has been validated.

Download preserves existing `.gclient` settings and imported Dao patches when
the shallow checkout already matches the locally available requested version tag,
adds the Windows target, then
runs hooks with the configured SDK. This fetches Windows runtime libraries,
resource tools and the native archive tools required by `mini_installer`.
Do not skip this sync just because a Mac build already exists.

For local compile verification and packaging:

```bash
DAO_BUILD_PLATFORM=windows npm run rebuild -- -- --release --target mini_installer -j 4
DAO_BUILD_PLATFORM=windows npm run rebuild -- -- --release --target dao_installer_ui
npm run package -- --platform windows
```

Both `--` separators forward arguments through the nested npm script. The
environment variable also selects the target during source import; individual
CLI commands accept `--platform mac|windows`, which takes precedence. The cross
release cache is `engine/src/out/dao-win-x64`; debug uses `dao-win-x64-debug`.
Native `dao` and `dao-debug` caches retain their existing names. Run Mac and
Windows builds sequentially because the imported Chromium sources are shared.
Unset `DAO_BUILD_PLATFORM` to return to native Mac development; `start` cannot
execute Windows binaries on macOS.

The output is `dist/dao-browser-<version>-windows-x64.exe` plus its SHA-256 file.
For a Windows attachment to an already published desktop tag, use:

```bash
npm run release:windows -- --dry-run
npm run release:windows
```

The second command builds and publishes the Windows installer under the existing
tag. Use `--skip-upload` for build/package only, or `--skip-build` to publish a
previously verified EXE using its local checksum. The Windows release does not
bump the desktop version and keeps macOS assets. Signing remains disabled. Script tests cover
cross-platform routing and tool invocation; a real Mac compilation and a
Windows install/launch/upgrade/uninstall test are still required before treating
the cross-produced artifact as release-verified.

### Windows installer and shared desktop releases

Windows uses Chromium's native `mini_installer`, including its installer,
uninstaller, shortcuts, default-browser registration, and upgrade logic.
The distributed EXE uses NSIS to package a Win32/WebView2 host and the native
backend. `scripts/windows-installer/native/host.cc` loads the fully inlined local
HTML from `scripts/windows-installer/web/`; its English and Simplified Chinese
strings live in `web/locales/`. The frontend sends fixed commands for folder
selection (`browse:<current path>`), installation, minimizing, closing and launch.
The host invokes the same outer
EXE with `/S /D=<root>`, reusing NSIS validation and native installation logic.
Session configuration uses a UTF-16 INI file to preserve Unicode paths.

The compact UI follows the supplied `dao-installer.html` design: a fixed 560 x 420
DIP window, custom caption buttons, centered 96px transparent logo, halo, ring,
inline path editing, and system light/dark themes. The reference logo lives in
`web/assets/dao-logo.png`; the EXE/taskbar icon still uses the Windows branding ICO.
WebView2's [non-client region support](https://learn.microsoft.com/en-us/microsoft-edge/webview2/reference/win32/icorewebview2settings9)
handles the title-bar drag region; runtimes without that interface use NSIS.
The folder picker opens at the current input's nearest existing parent and appends
`Dao` unless the selected folder already has that name. Existing installations
keep their registered root. The completion button launches Dao; closing exits
without launching. Version metadata is real; the prototype's sample size and
simulated percentage are not shown. The backend has no cancellation/progress API,
so installation uses an indeterminate ring and cannot be interrupted from the UI.
The per-user wrapper does not elevate or support installation in Program Files.

Missing/unusable WebView2 falls back to the original native NSIS pages without
downloading a runtime. `/NATIVE` forces this path; `/S` skips both UIs.
`scripts/windows-installer/theme.nsh` and `locales/` own the native fallback's
appearance and strings. Once the backend starts, the host waits for completion
and never opens a second installer on a renderer failure. Diagnostic host events
are appended to `%TEMP%\dao_installer_ui.log`; native install details remain in
`%TEMP%\dao_installer.log`.
The default per-user install is `%LOCALAPPDATA%\Dao\Application`; choosing
`D:\Apps\Dao` installs binaries into `D:\Apps\Dao\Application`. The wizard
supports writable local fixed drives, with a product-root limit of 180 characters.
It rejects Windows/Program Files, network and profile paths, and occupied
`Application` or `Temp` subdirectories. Do not store unrelated files in these
two installer-owned subdirectories. Upgrades/repairs lock the directory to the
registered installation. To move an existing installation, uninstall it while
keeping browsing data and rerun the wizard. Existing all-users installations
must be uninstalled before using this per-user wizard.

The internal native `mini_installer.exe --system-level` remains available for
administrative installs under `%ProgramFiles%\Dao\Application` with elevation;
the distribution wizard does not forward arbitrary native installer switches.
The default profile is `%LOCALAPPDATA%\Dao\User Data`, including
when launching the installed executable without CLI flags. Browser/HTML/PDF
registration uses Dao identities. Existing Chromium profiles are not migrated.

Packaging requires [NSIS 3](https://nsis.sourceforge.io/Download) on the build host.
For a Mac host, use `brew install makensis` as described above. On Windows,
Install it normally, put `makensis.exe` on PATH, or set `DAO_NSIS_DIR` to an
extracted portable distribution. A portable NSIS 3.13 extracted into
`.dao/tools/nsis-3.13/` is also detected. The compiler is only a packaging tool;
users do not need NSIS installed. Packaging rejects old `setup.exe` builds
without the `--dao-install-dir` capability and payloads older than `setup.exe`.
Compiler failures preserve the previous distribution EXE and checksum.

The WebView2 host requires Visual Studio C++ x64 tools and the Windows 10/11 SDK.
Its standalone target downloads a checksum-pinned Microsoft WebView2 SDK into
`.dao/tools/` and writes the host plus SDK notices into `.dao/installer/`:

```powershell
npm.cmd run rebuild -- -- --release --target dao_installer_ui
```

This target compiles only the small installer host; it does not run GN or touch
the Chromium build cache. Packaging requires a matching source/output fingerprint
and fails with that rebuild command if the host is missing or stale. HTML/CSS/JS
changes require only repackaging; native source and locale changes require the
host rebuild. SDK runtime binaries are not bundled.

Run the wizard checks without installing Dao or modifying its registration:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/tests/test_windows_installer.ps1
npx.cmd tsx scripts/tests/test-webview-installer.ts
```

This compiles the actual wizard with a harmless backend and a temporary registry
namespace. It checks editable fresh-install and locked repair directory pages,
Unicode/space-containing paths, failures, and preservation of unrelated files.
It also edits the directory in the actual first-page control and exercises the
progress/finish flow with the isolated backend. Opening the wizard must not
write to the selected installation directory. Use `-Language 1033` or
`-Language 2052` to verify English or Simplified Chinese, and optionally
`-CaptureDir .dao/installer-preview` to save screenshots of the hidden test
windows for visual inspection. It never presses the finish-page launch action.
The default NSIS language follows Windows; new locales belong in separate NSIS
language resource files. The WebView2 check runs the compiled host with a harmless
backend and a process-local debugging endpoint. It checks absent-runtime fallback,
real bridge messages, localized layout, inline path editing, retry, repair locking
and duplicate-submit protection. Add `--capture` to open the isolated test windows
visibly and save light/dark, path-edit, progress, error/details and completion
WebView2 screenshots into `.dao/installer-preview/` (hidden windows do not produce
compositor frames for screenshot capture).
These checks do not replace a real native installation and uninstall test in a
disposable account or VM.

Dao's COM GUID substitutions move the MIDL input into `gen/`. The MIDL patch
aligns only the original IDL path in copied compiler-settings comments; it still
validates generated interface code and binary type libraries against Chromium's
baselines. After importing, run this lightweight regression check without
invoking MIDL or compiling Chromium:

```powershell
python3 -m unittest scripts.tests.test_windows_midl
```

For incremental compile verification and an installer for local testing:

```powershell
npm.cmd run rebuild -- -- --target mini_installer -j 2
npm.cmd run rebuild -- -- --target dao_installer_ui
npm.cmd run package -- --debug
```

This produces `dist/dao-browser-<version>-windows-x64-debug.exe` and a matching
`.sha256` file. The debug installer uses the same Dao installation identity;
test it in a disposable Windows user or VM. `start:debug` still explicitly
selects the separate `Dao Debug` profile. Debug packages cannot be published
by the release command, which expects the filename without `-debug`.

`build:release` builds the browser target in `out/dao`; it does not create the
installer, bump the version, tag, or upload. If that build is already complete,
produce a local release installer:

```powershell
npm.cmd run release:windows -- --skip-upload
```

This imports normally, builds `mini_installer` incrementally in the same release
output directory and the separate `dao_installer_ui` host, then packages both.
It performs no Git or publication changes. Once `out/dao/mini_installer.exe`
is current, `npm.cmd run package` compiles the wizard into `dist/` and hashes
the resulting EXE. To verify native installer changes against an existing
release cache without switching build flavors:

```powershell
npm.cmd run rebuild -- -- --release --target mini_installer -j 2
npm.cmd run rebuild -- -- --release --target dao_installer_ui
npm.cmd run package
```

`--release` overrides the debug flag supplied by the `rebuild` npm script;
without it, `rebuild` still targets `out/dao-debug`. Native directory regression
tests are in `installer_util_unittests` with filter
`*GetChromeInstallPathWithPrefsTest.*` and can be built with the same rebuild
command by selecting that target. Test install/uninstall behavior in a disposable
Windows account or VM, not against a development machine's active Dao profile.

Desktop releases share one `dao.json.version.display` and one GitHub Release
named `v<version>`. The default `npm run release` builds both platforms on macOS.
For a Mac-only release, use `npm run release:mac`, then commit/push its metadata
and tag as directed. For a later Windows attachment, sync
that release's sources and tags before running:

```powershell
# Preview without building, uploading, changing versions, or creating tags.
npm.cmd run release:windows -- --dry-run
# Build an unsigned release installer and append it to the desktop release.
npm.cmd run release:windows
# Build/package locally without publishing or changing website metadata.
npm.cmd run release:windows -- --skip-upload
```

`release:windows` is `cli release --platform windows`; plain `cli release`
defaults to `--platform all`. The standalone Windows workflow reuses the current version without a
bump or new tag, imports normally without `--force`, builds `mini_installer`
in `out/dao` on Windows or `out/dao-win-x64` on Mac, and packages
`dao-browser-<version>-windows-x64.exe`. It requires native Windows x64 tools or
the configured Mac cross toolchain, and authenticated GitHub CLI (`gh auth login`),
but no signing credentials, R2 credentials, or Sparkle tools. Unsigned packages
can display Windows security prompts. This standalone command does not sign or
promote the Windows update feed; combined releases do.

The GitHub uploader preserves existing macOS assets and rejects a different
Windows installer for an already published version. It uploads only the EXE;
retries verify existing installers without adding checksum or metadata attachments.
`--skip-build` reuses the existing release EXE and checksum in `dist/`.
The tag's sources must match HEAD; release-only changes to
the display version, appcast, website metadata, and localized changelogs are permitted. Code changes
require a new desktop release. Before building and again before uploading, the
publisher checks for uncommitted source changes and verifies the tag against
`origin`; staged and untracked sources also prevent publication.
The internal Chromium engine version and native
versioned installation directories remain Chromium-versioned.

Successful Windows publication adds only `platforms.win` to
`website/public/info.json`; commit/deploy this metadata when ready. Subsequent
macOS releases preserve that Windows URL until the corresponding Windows
installer is published. Neither platform's release command commits or pushes
Git changes automatically. Android retains its independent release command.
An existing draft desktop release must be published before Windows assets are
attached. Windows metadata records its own version so download text remains
accurate when macOS advances first. Standalone packaging and `--skip-build`
trust the selected build/artifact; filenames and checksums do not prove which
source commit produced a binary. Use the normal release build for fresh releases.

### Setting up depot_tools

[depot_tools](https://commondatastorage.googleapis.com/chrome-infra-docs/flat/depot_tools/docs/html/depot_tools_tutorial.html#_setting_up) is a collection of tools built by the Chromium team for managing the Chromium source code. It provides `gclient` (dependency management), `gn` (build file generation), `autoninja` (parallel build), and other utilities required to fetch and build Chromium-based projects.

```bash
git clone https://chromium.googlesource.com/chromium/tools/depot_tools.git

# Add to your shell profile (~/.zshrc or ~/.bash_profile)
export PATH="$PATH:/path/to/depot_tools"
```

After adding to PATH, restart your terminal and verify:

```bash
gclient --version
```

> **Note:** On first run, depot_tools will automatically bootstrap the required Python environment. Ensure you have a working internet connection.

## Quick Start

```bash
npm install
npm run setup     # download chromium + apply patches
npm run rebuild   # re-import tracked sources and build Dao Browser
```

## Commands

| Command | Description |
|---------|-------------|
| `npm run download` | Fetch Chromium source at the version specified in `dao.json` |
| `npm run import` | Apply patches and copy Dao code into the Chromium tree |
| `npm run export -- <file>` | Export one explicitly scoped Chromium file into its patch |
| `npm run build` | Build Dao Browser (gn gen + autoninja) |
| `npm run package` | Package into a `.dmg` for distribution |
| `npm run package:zip` | Package into a `.zip` for distribution |
| `npm run setup` | download + import (first-time setup) |
| `npm run rebuild` | import + build (iterative development) |
| `npm run docs:check` | Validate maintained documentation commands, links, and Dao URLs |
| `npm run engine:cache:refresh` | Refresh the local `.dao/engine` warm cache for Git worktree workers |
| `npm run setup:worktree` | Initialize an externally-created Git worktree for agent work |
| `npm run archive:worktree` | Archive current worktree engine or dry-run stale primary copies |
| `npm run worktree:create -- <name>` | Create a Git worktree with a private copy-on-write cloned `engine/` |

## Development Workflow

1. Run `npm run setup` to fetch Chromium and apply all patches.
2. Make Dao-owned changes in `src/dao/` and Chromium integration changes in
   the matching file under `src/patches/`.
3. Run `npm run import` to synchronize the tracked sources into `engine/src`.
4. Run `npm run rebuild` after the related edits are complete.

`src/dao/` and `src/patches/` are the source of truth. Do not edit `engine/`
directly during routine development. When an explicitly scoped Chromium patch
debugging task requires engine-first iteration, export only the intentional
file with `npm run export -- <file>`; never run bare `npm run export`.

## macOS release debug symbols

Dao runs `dsymutil` with `--linker=classic --num-threads 1`. LLVM's classic
linker processes and releases each object's DWARF before analyzing the next
when explicitly limited to one thread. This reduces peak memory during large
framework dSYM generation while retaining full debug symbols. It can take
longer than overlapping analysis and emission.

If a release build reports that `dsymutil` died with `SIGKILL`, check macOS
memory-pressure diagnostics. A preceding ThinLTO cache-size warning is separate
from the dSYM failure. Resume compile verification using the existing release
cache, without signing or publishing:

```bash
npm run rebuild -- -- --release --target chrome -j 2
```

The outer `-j` limits build jobs; the linker-driver patch separately limits
`dsymutil`. This reuses the release build directory and GN configuration.
Changing the linker driver can still relink build tools and rebuild their
generated-file dependents on the first run.

## macOS fullscreen diagnostics

**Temporary investigation only:** remove these diagnostics after identifying
the unexpected immersive/fullscreen exit. Code sites use the searchable marker
`TODO(dao): temporary fullscreen`; every emitted record has `debug_only=1`.

Builds containing the fullscreen diagnostics write to the macOS unified log at
default level, including release launches without `--enable-logging`. They record
active-tab changes, fullscreen requests, native callbacks, failures, and state
changes. Browser records (`layer=browser`) include the app version, native window
number, selected tab index, tab count, Chromium/native fullscreen state,
app/window activation, and current modifier flags. Native state-machine records
(`layer=native`) include the controller identity, state, target fullscreen state,
requested/pending display, and deferred-close/frame-restoration flags. Bridge and
Cocoa callback records include the native window number; other native records
use `window=-1` and can be joined to those records by process and controller.

Requests, native exits, failures, and native toggle dispatches capture up to 24
stack frames. Match frames by process ID, `layer`, and event `id`; browser and
native layers have independent counters. No page URLs, titles, page content, or
typed text are recorded; records stay on the Mac.

The temporary input/timer records fill the gap left by stripped release stacks:

- `native-key` observes only Escape and left/right Command in Dao windows. It records the AppKit event type (`10` down, `11` up, `12` modifier change), original event timestamp, modifier flags, and repeat state. Command transitions arrive as modifier changes. The app-local monitor returns every event unchanged and stays installed for the process lifetime after the first diagnostic event. Chromium can bypass this monitor when it forwards Command-modified key-up directly to the key window, so an absent `native-key` record is not proof that no native release occurred.
- `escape-key` records Escape as received by Chromium's exclusive-access manager, including the Blink event type/modifiers, repeat state, feature flag, and both timer states. Compare it with `native-key` to find missing or reinterpreted events; AppKit and Blink numeric event types/modifiers use different enums.
- `escape-hold-start`, `escape-hold-stop` (native release or window deactivation), and `escape-hold-fire` trace the 1500 ms hold timer. Starting also arms the 500 ms exit-bubble timer. Native release observation can stop the timer before `escape-key` is logged, including when Cocoa discards an unmatched page key-up after native UI changes focus. A fire record means the callback ran; it does not by itself mean fullscreen exited.
- `exit-source-held-escape`, `exit-source-toggle`, `exit-source-tab`, and `exit-source-exclusive-access` identify the branch calling `FullscreenController::ExitFullscreenModeInternal()`. Pair the source with the following request/native transition for the same window; toggle records also include `user_initiated`.
- `exit-internal` records every call to the shared browser exit function, including callers without a known `exit-source-*` label. It records an attempt before guards, not proof that the window exited.
- `bridge-request-enter/exit`, `native-request-enter/exit`, `native-toggle`, and `native-toggle-dispatch` trace requests through the native state machine and into AppKit, including requests that are ignored or deferred.
- `cocoa-will-enter/exit-callback`, `cocoa-did-enter/exit-callback`, and the corresponding controller events record system-initiated transitions even when no browser request or known source precedes them.
- `cocoa-enter-failed-callback` and `cocoa-exit-failed-callback` record raw AppKit failures before guards; `cocoa-enter-failed`, `native-enter-rolled-back`, and `native-exit-rolled-back` distinguish failed transitions from normal exits, including rollback delivered through an ordinary completion callback.
- `native-cross-display-exit`, `native-move-display`, `native-restore-frame`, and `native-frame-restored` explain intermediate exits while moving fullscreen to another display.
- `state-before/after` record every normal state-machine transition, including pending transitions and task cancellation, without requiring a recognized cause.
- `native-window-bound`, `native-window-close-request`, `native-window-will-close`, `native-deferred-close`, and controller creation/destruction records identify window lifetime changes that can interrupt a transition. `native-transition-enter/exit-start/complete` join native controller and window identities; the event name records the callback direction independently of the current state snapshot.
- `native-immersive-enable/disable` record the native immersive UI calls separately from the window's fullscreen state; a disable call can be a no-op.

Verify that the real unified log contains records for direct native exits,
programmatic exits, failed transitions, cross-display transitions, raw failure
callbacks, and the browser-to-native path:

```bash
npm run rebuild -- -- --target chrome browser_tests -j 4
python3 scripts/check-fullscreen-diagnostics.py engine/src/out/dao-debug/browser_tests
```

The checker reuses Chromium's native state-machine tests and isolates each log
query by the test process ID. It checks emitted records, not source text. Native
display transitions are simulated by the existing state-machine test client;
the callback browser test exercises the actual window delegate.

After an unexpected exit, note the approximate time and collect promptly:

```bash
/usr/bin/log show --last 2h --style compact --predicate 'subsystem == "com.dao.browser" AND category == "fullscreen"' > /tmp/dao-fullscreen.log
```

macOS controls retention, so the log is not a permanent archive. Match events by
process ID and window number, then inspect the earliest exit event's stack.
`request-exit` before `native-exit-start` points to a Chromium request; a native
start first can indicate an AppKit-originated transition. A later `request-exit`
can be Chromium synchronizing that native change, so it is not by itself proof
of the original cause. `input_type` is only AppKit's current event type and may
refer to an earlier event. Stripped release stacks may need the matching build's
symbols for a precise caller. Every reached diagnostic site emits a record even
when its cause is unknown; this cannot guarantee disk persistence across process
termination, power loss, or macOS log retention. These diagnostics do not change
fullscreen behavior and only take effect after installing and launching a build
containing them.

Removal checklist after the cause is confirmed:

- Remove both `LogFullscreenDiagnostic` overloads, the app-local key monitor, and logging-only includes/declarations from `src/dao/browser/ui/views/dao_native_util_mac.{h,mm}`.
- Remove the temporary calls from `src/patches/chrome/browser/ui/views/frame/browser_view.cc.patch` and `browser_native_widget_mac.mm.patch`; preserve unrelated Dao changes in those patches.
- Remove logging from `src/patches/chrome/browser/ui/exclusive_access/exclusive_access_manager.cc.patch`, preserving `CancelPendingEscapeHold()` and its native-window callers. Delete `fullscreen_controller.cc.patch` if it still contains only diagnostics. Keep the window-specific Escape release hook in `chrome_browser_application_mac.mm.patch` and `dao_fullscreen_escape_mac_browsertest.mm`; these are the functional fix and regression coverage, separate from the temporary app-local diagnostic monitor.
- Delete the logging-only patches for `components/remote_cocoa/app_shim/native_widget_ns_window_fullscreen_controller.{h,mm}`, `native_widget_ns_window_bridge.mm`, and `views_nswindow_delegate.mm`.
- Remove `scripts/check-fullscreen-diagnostics.py`, `dao_fullscreen_diagnostics_mac_browsertest.mm`, and their temporary native-test registrations/dependencies in `dao_ui_sources.gni`.
- Remove this section, search for the marker and `LogFullscreenDiagnostic` to ensure no call sites remain, then run `npm run rebuild`.

## Project Structure

```
dao-browser/
├── dao.json          # Core config (Chromium version, branding)
├── scripts/          # TypeScript build toolchain (CLI)
├── src/
│   ├── patches/      # Patch files against Chromium (mirrors Chromium dir structure)
│   └── dao/          # Dao's own code (copied into engine/ on import)
├── configs/          # GN build arguments
└── branding/         # Brand assets (icons, logos)
```

## Packaging

After building, create a distributable package:

```bash
npm run package       # creates dist/dao-browser-<version>-mac-arm64.dmg
npm run package:zip   # creates dist/dao-browser-<version>-mac-arm64.zip
```

Options:
- `--zip` — produce a `.zip` instead of `.dmg`
- `--sign` — apply ad-hoc code signature (off by default)

## Architecture

Chromium source lives in `engine/` (gitignored). Only patch files and Dao's own
code are version-controlled. This follows the Zen Browser approach of maintaining
a clean separation between upstream and custom code.

For a full inventory of features Dao Browser adds on top of Chromium, see [features.md](./features.md).

## Installation Notes (Unsigned Builds)

Dao Browser is currently distributed without Apple notarization. macOS Gatekeeper will block the first launch. Use one of the following methods to open it:

**Method 1 — Right-click to open (simplest)**

1. Right-click (or Control-click) on `Dao Browser.app`
2. Select **Open** from the context menu
3. In the dialog that appears, click **Open**

You only need to do this once.

**Method 2 — System Settings**

1. Double-click the app (it will be blocked)
2. Open **System Settings → Privacy & Security**
3. Scroll down and click **Open Anyway** next to the Dao Browser message

**Method 3 — Terminal (recommended)**

```bash
xattr -cr /Applications/Dao\ Browser.app
```

This removes the quarantine attribute entirely. Run it once after each update.

> **Note:** On macOS Sequoia (15+), Method 1 may not work. Use Method 2 or 3 instead.
