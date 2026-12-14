# Tests

A headless harness (`harness/`) that runs the core of the app on the desktop:

- **Sources:** what each source of `../sources/` (definitions and Lua scripts, see `../sources/README.md`) makes of a few fixed mangas (`picks/<source>.txt`). This covers the info, the first and last chapters (and a hash of all of them and the summary), the page lists, the image links with their headers, and the first image after processing (its size and a hash of its pixels). It also covers the update of the manga list (`<source>-list`) for the sources where that takes few requests. The golden output was first written by the C++ sources the scripts replaced (they were the reference until all sources were scripts); where a script differs on purpose, its golden output was written by the script: `golden/MangaHere-list.txt` has the titles with their whitespace collapsed (20 of them had double spaces), and the genres of MangaHere and MangaTown are lists joined by ", ".
- **Cases:** made up responses of what the sites rarely have (`harness/cases.py`, `<source>-cases`): restarted and reset volumes, inserted chapters, anthologies, error popups, expired pages, failures. They are made again for every run (`fixtures/` isn't in the repository); their golden output was written by the C++ sources too. The cases of MangaPlus also load the pages (`CASES_WITH_PAGES` in `run.sh`).
- **jobs:** the contract of the download jobs and of the coroutines that wait for them (`src/task.h`), against a local test server (`harness/testserver.py`), and that the connections from before the WiFi was off aren't used again (against a server of the test that keeps them open, `UMR_WIFI_DELAY` of the desktop's device).
- **storage:** the cache layout, mangas and chapters by URL, the reading progress, the favorites, the sources (enabled, current, the list model of the dialogs), the manga lists and their updates, the repository (page images, joined updates, failed updates, a manga that its site moved to another URL), the reader (page turns and preloads, also across chapters and a manga switch), the updates of the favorites and the chapter downloads (failed pages, a retry, a cancel), against the same server and a fake source.
- **scripts:** the Lua engine (the sandbox, the limits on memory and on running without waiting, errors), its libraries (regular expressions with UTF-8 positions, text, html, json, protobuf), the sources of scripts (http, sleep, the conversions of what they return, the state of a list update for a retry, loading, the index and the registry, the updates of the sources: a file that is missing, an interrupted install, the removals with and without the favorites) and the definitions (`common.lua`: every section against a small site of the test server, and the checks when a definition is loaded), against the same server. The numbers that the scripts write are checked in a locale with a decimal comma (`de_DE` or `fr_FR`); without one the test says that it didn't check them.
- **index:** `../sources/index.yaml` lists all files of `../sources/`, and its sources load with the names it has for them. An entry whose files differ from the published ones (`origin/master` of the repository of the sources, the submodule `../sources/`; `SOURCES_BASE=<git ref>` for another ref of it) must have a newer version than there. Without `origin/master` the test says that it didn't check the versions; a `SOURCES_BASE` that isn't there fails it.
- **images:** the decoders: transparent pages end up on white (natively and on Qt's path, which takes the luma like the native decoders), and an image that would take too much memory (a large progressive JPEG, lossless WebP or lossy WebP with alpha) is refused, and not left to Qt's decoders.
- **power:** going to sleep and waking up (`SuspendManager`): the requests of the power key and the sleep cover, also the ones that come in while a step runs (on the Kobo Qt delivers queued input in the middle of the screensaver's show or hide), the buttons that are ignored while going to sleep and while the sleep cover is closed, a failed suspend and one that is refused for a moment (`UMR_SUSPEND_FAILS=1` / `2` and `UMR_SLEEP_COVER_CLOSED=1` of the desktop's device).
- **neon:** the NEON versions of the image code against their scalar versions, see [NEON](#neon) (`neon/run.sh`).

These tests don't ask the sites. Whether the sources still work with the sites is checked by `tests/run.sh live`, see
[Live check](#live-check).

```
tests/run.sh                    # all tests
tests/run.sh MangaDex storage   # some of them
tests/run.sh neon               # only the NEON test
tests/run.sh record MangaDex    # record the responses of MangaDex again
tests/run.sh live               # check the sources against their sites
```

`run.sh` builds the harness in `build/tests` of the repository. It uses `qmake6`; set `QMAKE` to use another one (the top of `run.sh` lists what else can be set, e.g. `TEST_TIMEOUT`: a run of the harness that takes longer than 10 minutes fails its test; the NEON test has no limit). The output, logs and diffs end up in `output/` there.

## Recorded responses

The source tests don't ask the sites. The harness answers every request of the app from the responses that were recorded in `fixtures/<test>/`: an `index.json` plus the bodies. All requests go through `NetworkAccessManager`, which lets the harness answer them. The output of a test is compared with `golden/<test>.txt`. A test fails if the output differs, or if the app makes a request that wasn't recorded (shown in the log). Some cases fail on purpose (`CASES_WITH_ERRORS` in `run.sh`): their tests accept the exit status of failed steps (1), but not that of a request that wasn't recorded (2) or of a crash.

`tests/run.sh record` asks the sites again. It records into `fixtures/<test>.new` and replays that: only if both succeed does it replace the recorded responses (the ones before stay in `fixtures/<test>.old`) and write the golden output from the replay. A recording with errors (no connection, a site that throttles) leaves the recorded responses and the golden output as they were. Only record with code that is known to work. The golden output then changes because the sites changed, and the diff of `golden/` shows how. (`record <source>-cases` writes the golden output of the cases with the sources as they are.)

To compare a change of a source with what it did before on many mangas, record a capture with the old one and replay it with the new one: `HARNESS_LIST_DUMP=<file>` writes all entries of a list update, `HARNESS_LIST_SAVE=1` saves it into the cache like the app (`--cache <dir>`, e.g. the lists of a release: `<dir>/mangalists/<id>_mangalist.dat`, with the id of the source, e.g. `mangadex`), `HARNESS_ALL_CHAPTERS=1` makes `capture` print all chapters, `HARNESS_REFETCH=1` loads each info a second time with the chapters as the known ones (like the update of a favorite), and `HARNESS_NO_PAGES=1` loads only the infos and chapters.

A change in behaviour that is intended updates the golden output in the same commit:

```
cp build/tests/output/<test>.txt tests/golden/
```

The recorded responses are not committed (`.gitignore`), because they contain the pages and images of the sites. They only exist where they were recorded. Without them, `run.sh` tells you to record them.

## Live check

`tests/run.sh live [SOURCE...]` checks the sources against their sites: whether the app can still read them, or a
site changed so that it can't. It asks the sites like the app does (through `MangaRepository`, with the source's
headers, retries and image processing), all sources at the same time, in about 15 s:

- **the list:** only the first pages of each part of it (`update.pageLimit` of the scripts, 2 pages,
  `HARNESS_LIST_PAGES=3` for 3), e.g. the first pages of the popular titles and of the catalogue, the first
  sitemaps. The update must work and must not miss anything (a partial list fails), the entries must be titles with
  the urls of a site, and the source must not ask for much more than those pages (a script that ignores
  `update.pageLimit` would load all of it, which takes up to 12 minutes).
- **the infos:** of the most popular manga of the list and of one from its middle (after the popular ones), as the
  app loads them. A manga that isn't there (licensed, gone: not found, 404) or has no chapters is skipped for the
  next one, up to 5. If the list fails, the mangas of `picks/<source>.txt` instead. Every field that the golden
  output of the source has (`golden/<source>.txt`: author, artist, status, year, genres, summary, coverUrl) must be
  in at least one of the mangas, and the cover must load.
- **the chapters:** of the oldest and the newest chapter of each manga the page list, the images of the first 2
  pages (downloaded and processed, they must decode) and the image of the last page (resolved).
- **the known urls:** the mangas of `picks/<source>.txt` must still be at their urls. The mangas above are taken from
  the list of today, so they never show that a site moved its mangas to other urls, which breaks the favorites of
  the users (MangaTown did in 2026: `<url>_1/`, the old urls answer 404). A manga that is gone is a warning, with
  the url that the list has its title at now. The app follows such a move for its favorites (see
  `MangaRepository::infoMoved()`), the recorded tests need new picks then (`harness pick`, `run.sh record`).

The sites change what they have every day, so there's no golden output: the checks are about what the app needs. A
failure (`FAIL` in `build/tests/output/<source>-live.txt`) is something that breaks the app for every manga, e.g. a
page of the site that its patterns don't match anymore, an image cdn that refuses the requests, a field that no
manga has. A warning (`WARN`) is something that can be the site's own data: a few odd titles (html, no title, the
same url twice; more than 10% of them fail), a missing image of a chapter whose other image loads, a cover that
doesn't load while others do, a chapter without pages. A source that fails is checked once more (a site that
didn't answer for a moment), the output of the first time stays in `output/<source>-live.1.txt`. The mangas that
were checked are in the output, e.g. to try one of them with `harness flow`.

The live check isn't part of `tests/run.sh` without arguments, which doesn't need the sites.

## The harness

```
harness [--cache <dir>] [--record <dir> | --replay <dir>] [--sources <dir>] <command>
  capture <source> <picks file>
  list <source>
  pick <source>                    # updates the list, prints mangas for a picks file
  live <source> [<fields> [<picks file>]]   # checks the source against its site, see "Live check"
  bench <source> <picks file> [rounds] [image rounds]   # the time of reading, best with --replay
  download <source> <title> <url> [chapters]   # the download manager, against the sites
  flow <source> <title> <url>      # reading, favorites and a chapter download through the core, then offline
  listflow <source>                # list updates and a cancelled one through the core
  jobs <port> | storage <port> | scripts <port>
  index <dir> [<base dir>]         # checks the index of a directory of sources
  images                           # the image pipeline
  power                            # going to sleep and waking up
```

Without `--record` or `--replay` the harness asks the sites. The sources are the ones of `sources/` of the repository (its path is built into the harness); `--sources` uses another directory of sources (e.g. a copy on the Kobo, or an older version to compare with). The cache is a temporary directory; `--cache` uses another one, e.g. one of the app (not for `flow`, `jobs`, `storage` and `scripts`: they write test data into it).

`index` checks `index.yaml` of a directory of sources: it lists all files of the directory, the files it lists are there, and every source loads with the name the index has for it. With a base directory (e.g. the published sources) it also checks that every entry whose files differ from the ones there has a newer version than there: the app only installs an entry with a newer version.

The harness also builds for the Kobo (`qmake harness.pro CONFIG+=kobo CONFIG+=release`), to time the replays there. It needs the offscreen platform plugin (`QT_QPA_PLATFORM_PLUGIN_PATH`), the recorded responses next to it and `--sources` with a copy of `sources/` (the path built into it is the one of the desktop).

`bench` times what reading asks of a source, for the mangas of a picks file: opening a manga (its info), opening a chapter (its page list), resolving a page and downloading and processing its image. It prints the median of each. With `--replay` the responses come without waiting, so the times are those of the app alone, e.g. to compare two versions of a source (`--sources`):

```
./harness --replay ../../tests/fixtures/MangaTown bench MangaTown ../../tests/picks/MangaTown.txt
```

`flow` and `listflow` drive `UltimateMangaReaderCore` the way the GUI does. They only run against the sites and check each step, with no golden output. `flow` then starts the core again offline, with the cache it left: its connect fails (`UMR_OFFLINE=1` makes the desktop's connection check fail, as on a Kobo whose WiFi is off). The favorite, its reading progress and the downloaded chapter work, not a single request is sent (one that would be fails and is counted), the work in the background ends without a message, and what would need a download (another chapter, a manga that isn't cached, a chapter download, the update of the manga list) only says "Not available offline." Then it connects again and checks that the downloads work again. Run them after changes to the core, for example with the first line of a picks file:

```
cd build/tests
./harness flow MangaTown "Tales of Demons and Gods" https://www.mangatown.com/manga/tales_of_demons_and_gods_1/
./harness listflow MangaPlus
```

Comick's CDN answers 429 for a few seconds until an image is in its cache: its images are retried for up to 31 s (`images` in `sources/comick.yaml`), a chapter download that still loses one says so.

## NEON

On the Kobo the image code runs NEON versions: the rotation (`src/imagerotate.cpp`), the line scans of the trimming, the luma expansion of WebP, the grey of the images of Qt's decoders on white and the xor of encrypted images (`src/simdkernels.h`), and the resize (`Simd::Neon::ResizeBilinear` in `thirdparty/simdimageresize.cpp`). The desktop and the harness run the scalar versions, so the golden output says nothing about the NEON ones. The scalar versions are compiled on every target (only the choice between the two depends on `__ARM_NEON__`), and `neon/neontest.cpp` compares each NEON version with its scalar one, bit for bit: on random data with widths and heights of every remainder mod 16, tiny ones, more than 64 rows and pages of the Kobo's size. Every buffer lies next to an inaccessible page, after it and then before it, so a read or write past either end crashes the test, which then says in which call.

```
tests/neon/run.sh          # builds it for the Kobo and runs it under qemu-arm-static, and for this machine
tests/neon/run.sh arm      # only the Kobo build
```

It doesn't need Qt: the Kobo build is static, made with the toolchain (`~/Projekte/kobo/x-tools/arm-kobo-linux-gnueabihf`, or `KOBO_TOOLCHAIN`) and the flags of the app. Without the toolchain or `qemu-arm-static` it says that it didn't run that build. On x86 it compares the scalar versions with themselves, which only shows that it builds. The binaries end up in `build/tests/neon/`. `neontest-arm` also runs on the Kobo itself (copied to `/tmp`); `neontest <seed>` uses other random data.
