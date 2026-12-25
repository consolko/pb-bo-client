![PocketBook client: library access and sync with BookOrbit](assets/readme/header-en.svg)

<p align="center"><strong>English</strong> · <a href="readme_RU.md">Русский</a></p>

<p align="center"><img src="assets/readme/status-en.svg" alt="Status: in development"> <img src="assets/readme/languages-en.svg" alt="Languages: EN / RU"></p>

An app for PocketBook 634. Connect to **BookOrbit 3.13.0 or later**, download books and open them in the built-in reader. The app can restore an EPUB or supported FB2 position on first download and sync it manually later.

[Features](#features) · [Screenshots](#screenshots) · [Installation](#install) · [Getting started](#start) · [Position sync](#sync) · [Building](#development)

> **In development.** The app targets firmware U634.6.10.3425. Main workflows have been tested in pbemu. Acceptance on a physical PB634 is still pending. Compatibility with other models and firmware versions is unconfirmed.

<a id="screenshots"></a>
## Interface

<table>
<tr><th>Catalog</th><th>Book details</th><th>Position selection</th></tr>
<tr>
<td><a href="assets/readme/catalog.png"><img src="assets/readme/catalog.png" width="260" alt="The client catalog in cover view"></a></td>
<td><a href="assets/readme/details.png"><img src="assets/readme/details.png" width="260" alt="Book details with format selection and download action"></a></td>
<td><a href="assets/readme/sync.png"><img src="assets/readme/sync.png" width="260" alt="Comparing PocketBook and BookOrbit reading positions during a conflict"></a></td>
</tr>
</table>

Captured in pbemu with firmware U634.6.10.3425, using test books and the Russian interface. The app also has a full English interface, selectable in Settings.

<a id="features"></a>
## Features

- **Library.** Browse covers and collections or search by title, author or series. Catalog searches accept up to 200 characters. Longer queries stay in the field for editing. The Downloads tab still accepts up to 500 characters.
- **Book details.** View the description, edition, reading status, personal rating including half stars, notes and collections. The app caches these details for offline reading.
- **Downloads.** Choose a file, format and folder; cancel, retry and check SHA-256 integrity. Keep several formats of the same book. Maximum file size: 100 MiB.
- **Offline reading.** The Downloads tab works without signing in. Book metadata and covers are cached on the device. EPUB, FB2, PDF, TXT and DJVU open in the built-in reader. Other formats can be downloaded, but cannot be opened from the client yet.
- **Reading position.** Manually exchange EPUB and supported FB2 progress with the server for one file or all downloaded syncable files belonging to the current connection. A first download waits briefly for native library registration and restores an exact server position when no local position conflicts. Conflicts require an explicit choice.
- **Connections and settings.** Multiple saved servers, HTTPS sign-in, session renewal and sign-out. Switch between English and Russian without restarting. Enable the operation log in Settings.

<a id="install"></a>
## Installation

Before trying a new build, back up the previous `bookorbit.app`, the client data directory, your books and their native reading data. Start with a separate test account and EPUB. Emulator checks do not replace testing on a physical device after USB disconnection and reboot.

Copy `bookorbit.app` into **`applications/`** in the reader's internal storage, safely eject it, and launch the app from the PocketBook application list. The device path is `/mnt/ext1/applications/bookorbit.app`.

To roll back, close the app and restore the previous executable and, if necessary, its matching data backup. Replacing the executable alone does not undo position sync already performed.

<a id="start"></a>
## Getting started

The minimum supported server version is **BookOrbit 3.13.0**. The app checks the server version and the `reading-progress` feature after sign-in and session restoration. If the server needs an update, the feature is missing or the check fails, position sync stays unavailable. You can still read downloaded books.

1. Open the app and tap **Sign in** in the header. To add another server later, go to **Settings** → **Saved connections** → **Add**.
2. Enter the server address, such as `https://books.example.org`, your username and password. Tap **Sign in**. Use the server's base address without `/api/v1`.
3. If needed, go to **Book download folder** → **Choose folder…**. This setting affects new downloads; existing books stay where they are.
4. Open **Catalog** or **Collections**, choose a book and format, then tap **Download …**.
5. Once downloaded, tap **Read …**. If the file is still being registered in the built-in library, wait and try again. You can also open the downloaded book from the PocketBook library.

When you have downloaded books, the app opens **Downloads**. You can read them immediately, including while BookOrbit restores your session. With Wi-Fi off, the app waits until you request server data before prompting you to connect.

Switching tabs restores the search field, page and scroll position. Tap the active **Catalog** or **Collections** tab again to refresh its results from the server. The app remembers your place until you close it, sign out or switch accounts.

In **Settings** → **Interface language**, choose **English**, **Русский** or **Follow system**. Your choice is stored on the device and applies to all saved connections. Book titles, descriptions and other server content retain their original language.

<a id="sync"></a>
## Position sync

Close books in the built-in reader and return to the app. **The Home button does not close a book.** Open **Sync** and tap **Sync all books** to process every supported download for this connection, one file at a time. Filters only change the list on screen. **Stop after current file** lets the current file finish and leaves the rest untouched.

For a single EPUB or supported FB2, use **Sync reading position** in the book details. You can also open a book from the **Sync** list and select the file you want to sync. After receiving a position, open the book as usual.

Review batch results in **Sync**. For a conflict, open the book, select the affected file and tap **Choose position**. Then select **Use reader position** or **Use BookOrbit position**. Tap **Decide later** to keep both positions and return to the conflict later.

If another device changes the server position during sync, the app checks the new position against the last confirmed pair. If both sides have changed and disagree, both positions remain available for review. After a lost or incomplete upload response, run sync again. The app reads the server position before deciding what to do next.

### File checks and limits

- Position sync uses an exact **CFI** coordinate. Percentages are estimates. Neither percentages nor device clocks decide which position wins a conflict. BookOrbit accepts outgoing CFIs up to 2,000 characters. Longer coordinates stay intact on the reader.
- **Experimental FB2:** the original file stays unchanged and no auxiliary EPUB is created. The adapter supports prose, nested chapters, inline formatting, empty lines and notes. Metadata covers and long prose sections are supported. Images inside the reading body, tables, poems and individual paragraphs over 60,000 UTF-16 units stop sync without changing progress. Files over 16 MiB and unrecognized structures/coordinates are also rejected. The native model is pinned to U634.6.10.3425 and its reader library hash; the Foliate conversion was checked against BookOrbit source `55110d5b449db7e471d2a8e1ba370c15fb3cb018`. This is not general FB2 compatibility.
- Regular sync checks the local SHA-256 and the file's membership in the server book without downloading the book again. To detect a server replacement under the same file ID, use **Verify library files** in Settings. It downloads and compares all formats for this account, one at a time. You can cancel it. A mismatch pauses position sync and keeps the local copy readable. A matching check or an explicit **Download again** clears a normal file mismatch.
- After a server-side book merge, the app checks that the new book lists the same file ID and verifies the server copy against the local SHA-256. It moves only the verified edition and keeps its file, positions and unresolved changes. If either check fails, the local copy stays linked to the old book. Refresh the details to check the link again. When a merge interrupts sync, start sync again after verification.
- Incoming positions use the built-in library's internal API, only on U634.6.10.3425 with a verified `libframework2.so` hash and closed books. Other firmware/library versions block position application.
- Uploads stop if the app cannot preserve a page number, narration position, Kobo or KOReader data.
- **There is no background sync.** Opening a book from the library, leaving the reader, sleep and wake do not initiate sync. Use the app's sync controls.

<a id="development"></a>
## Building and maintenance

The client is written in C++20 and Qt Quick/QML. On the reader, it uses Qt 6.8.2 and InkView from the firmware. The interface, icons and translations are embedded in `bookorbit.app`.

<details>
<summary>Building for PocketBook</summary>

You need Git and Docker or Podman. The container supplies the compiler, CMake, Qt and cross-compilation libraries. The commands choose a pinned Linux builder image for the host architecture. The x86-64 image matches the release workflow. The ARM64 image is used for local builds. On macOS and Windows the container runs in a Linux VM.

From the cloned client repository containing `CMakeLists.txt`, get [pocketbook-sdk-qt6](https://github.com/fstanis/pocketbook-sdk-qt6) in a sibling folder:

```bash
git clone https://github.com/fstanis/pocketbook-sdk-qt6.git ../pocketbook-sdk-qt6
git -C ../pocketbook-sdk-qt6 checkout 754e436c7c24b4e2695154e2efffbf7447b4130e
git -C ../pocketbook-sdk-qt6 submodule update --init --depth 1
```

The SDK includes a large PocketBook submodule. Allow several gigabytes for it and the container image. If you already have the SDK, use the existing checkout at the pinned commit with its submodule initialized.

From the client repository root:

```bash
BO_SOURCE="$PWD"
BO_SDK="$(cd ../pocketbook-sdk-qt6 && pwd)"
case "$(uname -m)" in
  x86_64|amd64) BO_IMAGE="ghcr.io/fstanis/pocketbook-sdk-qt6-builder@sha256:4015337a8c57c56b54239861e41487922b49779b0e0a277637ae53e311103344" ;;
  arm64|aarch64) BO_IMAGE="ghcr.io/fstanis/pocketbook-sdk-qt6-builder@sha256:4028eba9874caf760592e9d3e81b8f396ef78413c74758a4608fa0a4a8eff62a" ;;
  *) BO_IMAGE="" ;;
esac

docker run --rm \
  -v "$BO_SOURCE:/src" \
  -v "$BO_SDK:/sdk:ro" \
  -w /src "${BO_IMAGE:?Requires an amd64 or arm64 host}" bash -lc \
  'cmake -S . -B build/pocketbook \
    -DPOCKETBOOK_QT_SDK=/sdk \
    -DCMAKE_BUILD_TYPE=Release \
    -DBOOKORBIT_CHECKS=OFF && \
   cmake --build build/pocketbook -j2'
```

For Podman, replace `docker run --rm` with `podman run --rm --userns=keep-id`. The image sets `CMAKE_TOOLCHAIN_FILE`; you do not need to install the old PocketBook compiler separately.

Output: **`build/pocketbook/bookorbit.app`**, ARMv7 with softfp ABI. Qt and system libraries are supplied by the reader firmware and are not bundled into the executable.

The versioned `tools/` folder contains development and test tools. Ordinary builds do not need these tools. `BOOKORBIT_CHECKS` defaults to `OFF`; enable it to build integration checks.

</details>

<details>
<summary>Building for desktop</summary>

The desktop build supports the interface and server API. Integration with the built-in library and PocketBook position sync require a device build.

The desktop build requires **CMake 3.21+**, a C++20 compiler, **Qt 6.5+** with Core, Gui, Qml, Quick, Network, Sql and Xml, the QtQuick.Controls and QtQuick.Layouts QML modules, and zlib. The following commands include the SQLite driver used by the desktop checks on Debian or Ubuntu with a suitable Qt version.

```bash
sudo apt-get install build-essential cmake qt6-base-dev qt6-declarative-dev \
  qml6-module-qtquick qml6-module-qtquick-controls qml6-module-qtquick-layouts \
  qml6-module-qtquick-templates qml6-module-qtquick-window \
  qml6-module-qtqml-workerscript qt6-svg-plugins libqt6sql6-sqlite zlib1g-dev

cmake -S . -B build/desktop -DCMAKE_BUILD_TYPE=Release -DBOOKORBIT_CHECKS=OFF
cmake --build build/desktop -j2
./build/desktop/bookorbit --server https://books.example.org
```

You can also change the server address in the interface. If Qt is outside the standard search paths, pass `-DCMAKE_PREFIX_PATH=/path/to/Qt` to CMake. Use separate build directories for desktop and PocketBook.

</details>

<details>
<summary>App data and diagnostics</summary>

Client data is stored in `/mnt/ext1/applications/bookorbit/`:

| Relative path | Contents |
|---|---|
| `accounts.json` | Saved server addresses and usernames |
| `preferences.json` | Interface language, download folder, book order and diagnostic setting |
| Connection directories | Download records and position journals in `records/<fileId>.json`, selected editions in `file-choices.json`, covers and session |
| `diagnostic.log` | Operation log, when enabled |
| `certificates/<server-hostname>.pem` | Additional trusted CA for the named server |

The app creates its data directory on first launch. Books are saved to your chosen folder, defaulting to `/mnt/ext1/Books` if it exists, otherwise `/mnt/ext1/books`. The download folder must be on the same filesystem as the client data. Desktop data uses `QStandardPaths::AppLocalDataLocation` for the application name `bookorbit`.

**Passwords are not saved.** The app stores a refresh token in the connection's `session.json`. On filesystems with per-file permissions it requires owner-only access. On FAT and exFAT, anyone with access to the storage can read the token. Keep backups private. Signing out removes the local session and keeps downloaded books.

Enable diagnostics in Settings to write the operation log to `diagnostic.log`.

</details>

<details>
<summary>Server and HTTPS</summary>

The client uses `clientKind: native` sign-in and the BookOrbit 3.13.0 API. Earlier servers are unsupported.

| Request | What the client checks |
|---|---|
| `GET /api/v1/app-info` | Server version 3.13.0 or later and `reading-progress` in `features` |
| `POST /api/v1/books/query` | Search text up to 200 characters. The card and offline cache use `ratingExact` when available and fall back to `rating` for a missing or null value. |
| `GET /api/v1/reading-progress?fileId=…` | The current position and server timestamps for one edition |
| `GET /api/v1/reading-progress?bookId=…` | Positions for a book's files, matched by `fileId` to find the primary edition |
| `PUT /api/v1/reading-progress` | A conditional text write with `text.cfi`, `percentage` and `editedAt`. The API accepts up to 25 distinct file IDs. **Sync all books** sends one at a time. |

Before each upload, including after a restart, the client reads the current server position and uses the later of `updatedAt` and `text.updatedAt` for `editedAt`. For an empty position with no timestamp it uses `1970-01-01T00:00:00.000Z`. A nonempty position without a usable timestamp blocks upload. The server may accept a write in the same millisecond or insert a row if the previous one was deleted. These timestamps cannot detect every concurrent edit.

A `saved` result must match both the file ID and the outgoing CFI. The client then confirms the position with a fresh GET. A `superseded` result triggers a new comparison with the server position. After HTTP 401, a lost response or an incomplete result, the client retains the unconfirmed `outgoing` entry and skips automatic PUT replay.

Only a 404 with `errorCode=BOOK_MERGED` and a valid `errorMeta.targetBookId` starts a merge check. A plain 404 leaves the original book linked. When the new file or its membership differs, the record keeps the target ID in `mergedInto`. A matching file hash alone cannot clear that block.

Normal builds accept HTTPS only and verify server certificates. For a private certificate authority, place its public PEM certificate in `certificates/<server-hostname>.pem` inside the client data directory, for example `certificates/books.example.org.pem`. Do not put the private key there.

The sources retain the default address `https://books.lan` and a public CA from the local test environment in `resources/books-lan-ca.pem`. That CA is added only for the hostname `books.lan`. Enter your own server address in Settings.

</details>

<details>
<summary>Source layout</summary>

| Path | Purpose |
|---|---|
| `src/main.cpp` | Application and Qt/QML startup |
| `src/client.*` | Coordinates user actions and exposes state to QML |
| `src/bookorbit_session.*`, `src/session_credentials.*`, `src/reading_progress.*` | HTTP, sessions and the reading position API |
| `src/catalog.*`, `src/library_projection.*` | Catalog navigation, book details and list updates |
| `src/download_registry.*`, `src/download_job.*`, `src/book_merge_job.*` | Local records, downloads and verified book merges |
| `src/progress_sync_job.*`, `src/sync_batch.*` | Per-file position exchange and batch control |
| `src/device.*`, `src/reader_database.*` | InkView, native reader integration and library data |
| `src/progress.*` | EPUB CFI validation, direct FB2 coordinate mapping and approximate reading percentage |
| `src/i18n.h` | Language selection and translation of saved messages |
| `qml/` | Interface, icons and QML resources |
| `translations/` | Qt Linguist catalogs (`.ts`) and embedded translations (`.qm`) |
| `resources/` | Other application resources |
| `CMakeLists.txt` | Desktop and PocketBook builds |

</details>

<details>
<summary>Automated checks</summary>

GitHub Actions builds the desktop app in Debian trixie with Qt 6 and runs CTest. Checks use temporary data, synthetic books and an HTTP server on a random local port. No credentials or live BookOrbit server are required. The checks also need Python 3 and OpenSSL.

```bash
cmake -S . -B build/desktop -DCMAKE_BUILD_TYPE=Debug -DBOOKORBIT_CHECKS=ON
cmake --build build/desktop -j2
ctest --test-dir build/desktop --output-on-failure
```

The full `client_integration` check emulates the PocketBook storage layout and needs writable `/mnt/ext1/books` and `/mnt/ext1/applications`. Run it in a disposable Linux container, as in `.github/workflows/desktop.yml`, never on mounted storage from a real reader. Other checks use temporary directories:

```bash
ctest --test-dir build/desktop -R 'reading_progress_contract|audit_regressions|mock_contract|language_ui|translation_catalogs' --output-on-failure
```

`tools/run_desktop_checks.py` starts the test server and passes `BOOKORBIT_TEST_ENDPOINT` to the check executable. Production builds do not use this variable. Desktop CTest does not establish device compatibility or validate the private firmware ABI.

### Changes after the audit

- `reading_progress_contract` checks the BookOrbit 3.13.0 data format. The integration checks cover session recovery, stale writes, partial results, book merges and cached ratings.
- Downloading an existing file again first retrieves its current metadata. Before replacing the old copy, the new EPUB is checked for container, OPF, spine and local resource validity. This is a limited structural check, not EPUBCheck.
- A simple DOCTYPE without external identifiers or an internal subset is accepted. Comments and CDATA are treated as logical CFI text fragments; equivalent validated coordinates do not cause false conflicts.
- Checking a specific coordinate does not require parsing the other chapters. If the API or native setter requires a percentage and it cannot be estimated, the write is blocked with an explanation. A zero percentage is not substituted.
- Messages from quick actions stay on the original screen; cover URLs are refreshed separately. The automatic three-way comparison decision is implemented in `sync_decision.h`.

The file worker owns the EPUB and FB2 caches. Library and sync models update individual rows when a file status changes. Acceptance on a physical PB634 remains a separate step.

</details>

<details>
<summary>Adding a translation</summary>

English is the source language. QML uses `qsTranslate("BookOrbit", ...)`; C++ uses `QCoreApplication::translate("BookOrbit", ...)`. The Russian catalog is `translations/bookorbit_ru.ts`. The `Legacy` context in `bookorbit_en.ts` translates messages saved by older Russian-only versions; do not update that catalog with `lupdate`.

Use Qt Linguist to edit the Russian translation. After changing source text, update and compile the catalogs with the Qt 6 tools (`qt6-l10n-tools` on Debian):

```bash
/usr/lib/qt6/bin/lupdate src qml -ts translations/bookorbit_ru.ts
/usr/lib/qt6/bin/lrelease translations/bookorbit_ru.ts translations/bookorbit_en.ts
python3 tools/check_translations.py
```

Commit both `.ts` and `.qm` files; normal application builds do not require Linguist. To add another language, create `translations/bookorbit_<code>.ts`, translate every message in the `BookOrbit` context, compile it to `.qm`, and add it to `qml/app.qrc`. Register its code and native name in `interfaceLanguages()` in `src/i18n.h`; Settings and system-language selection use that registry automatically. Extend the language and catalog coverage checks. Unsupported system languages use English.

</details>

## Application updates

Starting with **1.1.0**, BookOrbit checks [GitHub Releases](https://github.com/consolko/pb-bo-client/releases) for updates. A connected startup checks at most once per 24 hours; automatic checks can be disabled. Settings also provides a manual check. Download and installation require user actions.

The app downloads `bookorbit-pb634.zip` and checks its checksum, Ed25519 signature, version and PB634 / U634.6.10.3425 compatibility. Installation replaces only `applications/bookorbit.app` and closes BookOrbit; reopen it from the applications menu. Books and settings are preserved. No previous version or automatic rollback is retained.

Install 1.1.0 initially over USB: close BookOrbit, copy `bookorbit.app` from the ZIP into `applications/`, preserve `applications/bookorbit/`, then safely eject the reader. Later releases can be installed in the app. Enable the diagnostic log in Settings before reproducing an update error.

<details>
<summary>Preparing a release</summary>

`resources/update-public-key.hex` contains the public key embedded in the app. Keep its Ed25519 private key outside the repository and add the full PEM as the GitHub Actions repository secret `BOOKORBIT_UPDATE_SIGNING_KEY`. Keep a protected backup: rotating this key requires a separate transition for installed clients.

Update `BOOKORBIT_VERSION` in `CMakeLists.txt`, push the reviewed changes and run **PocketBook release** with `vX.Y.Z`, or push that tag. The workflow runs tests, builds the ARM app, signs the ZIP and creates a draft release with `bookorbit-pb634.zip` and an external `SHA256SUMS`. It checks key, version and commit consistency; a missing key fails the release. Validate the build, then publish the draft as a regular release. The app discovers only published releases with a higher version than its own.

</details>
