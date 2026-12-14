#!/bin/bash
# Builds the test harness and runs the tests, see tests/README.md.
#   tests/run.sh                  all tests
#   tests/run.sh NAME...          some of them: a source of sources/ (MangaDex), the update of its list
#                                 (MangaHere-list), made up cases of a source (Comick-cases), jobs, storage,
#                                 scripts, index (sources/index.yaml lists the sources, they load, the changed
#                                 ones have newer versions), images (transparent pages, the memory limits of the
#                                 decoders), power (going to sleep and waking up), neon (the NEON image code against
#                                 its scalar versions, tests/neon/run.sh)
#   tests/run.sh record [NAME...] records the responses of the sites again and the golden output with them
#   tests/run.sh live [SOURCE...] checks the sources against their sites, whether the app can still read them (the
#                                 first pages of the lists, the infos, covers, chapters, pages and images of a few
#                                 mangas), all of them at the same time; HARNESS_LIST_PAGES: the pages of each part
#                                 of a list (default 2)
# QMAKE (default qmake6), BUILD_DIR (default build/tests of the repository), MAKE_JOBS (default the number of cores),
# TEST_SERVER_PORT (the port of testserver.py, default a free one), TEST_TIMEOUT (the seconds a run of the harness
# may take, default 600) and SOURCES_BASE (the git ref of the repository of the sources, the submodule sources/,
# whose sources the index test compares the versions with, default origin/master) can be set in the environment.
set -u

TESTS=$(cd "$(dirname "$0")" && pwd)
SOURCES_DIR=$(dirname "$TESTS")/sources
if [ ! -f "$SOURCES_DIR/index.yaml" ]; then
    echo "sources/ is empty, it's a submodule: git submodule update --init"
    exit 2
fi
BUILD=${BUILD_DIR:-$(dirname "$TESTS")/build/tests}
QMAKE=${QMAKE:-qmake6}
PORT=${TEST_SERVER_PORT:-0}
TIMEOUT=${TEST_TIMEOUT:-600}

SOURCES="Comick MangaDex MangaHere Mangakakalot MangaPlus MangaTown"
# the list updates of the other sources take too many requests (MangaDex ~700 pages, MangaTown ~800 pages,
# Comick ~200 MB of sitemaps)
LISTS="MangaHere-list Mangakakalot-list MangaPlus-list"
# made up responses of cases that the sites rarely have (tests/harness/cases.py)
CASES="Comick-cases MangaDex-cases MangaPlus-cases"
# the cases of these sources are about their pages too
CASES_WITH_PAGES="MangaPlus"
# some cases of these sources fail on purpose (exit status 1)
CASES_WITH_ERRORS="Comick MangaPlus"

record=0 live=0
if [ "${1:-}" = record ]; then
    record=1
    shift
elif [ "${1:-}" = live ]; then
    live=1
    shift
fi
names=("$@")
if [ ${#names[@]} -eq 0 ] && [ $live = 1 ]; then
    names=($SOURCES)
elif [ ${#names[@]} -eq 0 ]; then
    names=($SOURCES $LISTS $CASES)
    [ $record = 0 ] && names+=(images power jobs storage scripts index neon)
fi

mkdir -p "$BUILD" && cd "$BUILD" || exit 2
if [ ! -f Makefile ]; then
    "$QMAKE" "$TESTS/harness/harness.pro" CONFIG+=debug > /dev/null || exit 2
fi
if ! make -j"${MAKE_JOBS:-$(nproc)}" > make.log 2>&1; then
    grep -E "error|Error" make.log | head -30
    exit 2
fi

# the harness's temporary caches (images, manga lists) can be large
export TMPDIR=$BUILD/tmp
mkdir -p "$TMPDIR" output "$TESTS/golden" "$TESTS/fixtures"

server=
cleanup() { [ -n "$server" ] && kill "$server" 2> /dev/null; }
trap cleanup EXIT
start_server() {
    [ -n "$server" ] && return
    # a server of this run, with its state fresh: it writes its port once it listens
    local ready=$TMPDIR/testserver.port
    rm -f "$ready"
    python3 -I "$TESTS/harness/testserver.py" "$PORT" > "$ready" &
    server=$!
    local i
    for ((i = 0; i < 50; i++)); do
        [ -s "$ready" ] && break
        kill -0 "$server" 2> /dev/null || break
        sleep 0.1
    done
    if [ ! -s "$ready" ]; then
        echo "testserver.py didn't start on port $PORT (in use? set TEST_SERVER_PORT)"
        exit 2
    fi
    read -r PORT < "$ready"
}

# a hang (a coroutine that never goes on) fails the test instead of stopping the run; in the foreground, so that
# Ctrl-C reaches the harness and stops the run (in a process group of its own only bash would get it, and go on)
run_harness() {
    timeout --foreground -k 10 "$TIMEOUT" ./harness "$@"
}

failed=0
report() {
    printf '%-24s %s\n' "$1" "$2"
    [[ $2 = ok* ]] || failed=1
}

# a test of a source: replayed and compared with the golden output, or recorded
source_test() {
    local name=$1
    shift
    local fixtures=$TESTS/fixtures/$name golden=$TESTS/golden/$name.txt
    if [ $record = 1 ]; then
        # into a new directory, the old responses stay until the new ones work: the golden output is their replay
        # (it has the last response of a url that was asked more than once)
        local new=$fixtures.new
        rm -rf "$new"
        run_harness --record "$new" --sources "$SOURCES_DIR" "$@" > "output/$name.txt" 2> "output/$name.log"
        local status=$?
        if [ $status != 0 ]; then
            report "$name" "recorded with errors (exit $status), the old responses stay, see $BUILD/output/$name.txt"
            return
        fi
        run_harness --replay "$new" --sources "$SOURCES_DIR" "$@" > "output/$name.txt" 2>> "output/$name.log"
        status=$?
        if [ $status != 0 ]; then
            report "$name" "its replay FAILED (exit $status), the old responses stay, see $BUILD/output/$name.log"
            return
        fi
        # the ones before are kept once
        rm -rf "$fixtures.old"
        [ -d "$fixtures" ] && mv "$fixtures" "$fixtures.old"
        mv "$new" "$fixtures"
        cp "output/$name.txt" "$golden"
        report "$name" ok
        return
    fi

    if [ ! -f "$fixtures/index.json" ]; then
        report "$name" "no recorded responses: tests/run.sh record $name"
        return
    fi
    run_harness --replay "$fixtures" --sources "$SOURCES_DIR" "$@" > "output/$name.txt" 2> "output/$name.log"
    local status=$?
    if [ $status = 124 ]; then
        report "$name" "TIMED OUT, see $BUILD/output/$name.log"
    elif [ ! -f "$golden" ]; then
        report "$name" "no golden output, see $BUILD/output/$name.txt"
    elif ! diff -u "$golden" "output/$name.txt" > "output/$name.diff"; then
        report "$name" "DIFFERS, see $BUILD/output/$name.diff"
    elif [ $status != 0 ] && { [ -z "${errors_expected:-}" ] || [ $status != 1 ]; }; then
        report "$name" "FAILED (exit $status), see $BUILD/output/$name.log"
    else
        report "$name" ok
    fi
}

# The check of a source against its site (live): its result for report. A source that fails is checked once more (a
# site that didn't answer for a moment), the output of the first time is kept in output/<source>-live.1.*.
live_test() {
    local name=$1 out=output/$1-live attempt status first= fields picks=$TESTS/picks/$1.txt
    # the fields of the infos that its golden output has: at least one manga must have each
    fields=$(sed -n -E 's/^  (author|artist|status|year|genres|summary|coverUrl): .+/\1/p' \
        "$TESTS/golden/$name.txt" 2> /dev/null | sort -u | paste -sd , -)
    # its mangas if the list fails
    [ -f "$picks" ] || picks=
    rm -f "$out".1.*
    for attempt in 1 2; do
        run_harness --sources "$SOURCES_DIR" live "$name" "$fields" "$picks" > "$out.txt" 2> "$out.log"
        status=$?
        [ $status = 0 ] && break
        [ $attempt = 2 ] && break
        first=$(live_failure "$out" $status)
        mv "$out.txt" "$out.1.txt"
        mv "$out.log" "$out.1.log"
    done
    if [ $status != 0 ]; then
        # (the harness didn't run: a source that isn't there or doesn't load, see the log)
        local file=$out.txt
        [ $status != 1 ] && [ $status != 124 ] && file=$out.log
        echo "$(live_failure "$out" $status), see $BUILD/$file"
        return
    fi
    local result=ok warnings
    [ -n "$first" ] && result+=" the second time (the first: $first)"
    warnings=$(grep -c '^WARN ' "$out.txt")
    [ "$warnings" != 0 ] && result+=", $warnings warnings, see $BUILD/$out.txt"
    echo "$result"
}
# what failed in output/<source>-live (.txt and .log), by the exit status of the harness
live_failure() {
    case $2 in
        124) echo "TIMED OUT" ;;
        1) echo "FAILED: $(sed -n 's/^FAIL //p' "$1.txt" | head -n 1)" ;;
        *)
            # e.g. "unknown source X"
            local line
            line=$(head -n 1 "$1.txt" 2> /dev/null)
            echo "FAILED (exit $2)${line:+: $line}"
            ;;
    esac
}

if [ $live = 1 ]; then
    # each source has its own site
    for name in "${names[@]}"; do
        live_test "$name" > "output/$name-live.result" &
    done
    wait
    for name in "${names[@]}"; do
        report "$name-live" "$(cat "output/$name-live.result")"
        rm -f "output/$name-live.result"
    done
    exit $failed
fi

for name in "${names[@]}"; do
    case $name in
        images | power)
            [ $record = 1 ] && continue
            run_harness "$name" > "output/$name.txt" 2> "output/$name.log"
            case $? in
                0) report "$name" ok ;;
                124) report "$name" "TIMED OUT, see $BUILD/output/$name.log" ;;
                *) report "$name" "FAILED, see $BUILD/output/$name.txt" ;;
            esac
            ;;
        neon)
            [ $record = 1 ] && continue
            # (run.sh changed into the build directory)
            BUILD_DIR=$PWD bash "$TESTS/neon/run.sh" > "output/$name.txt" 2>&1
            case $? in
                0) report "$name" "$(tail -n 1 "output/$name.txt")" ;;
                1) report "$name" "FAILED, see $BUILD/output/$name.txt" ;;
                *) report "$name" "didn't build, see $BUILD/output/$name.txt" ;;
            esac
            ;;
        jobs | storage | scripts)
            [ $record = 1 ] && continue
            start_server
            run_harness --sources "$SOURCES_DIR" "$name" "$PORT" > "output/$name.txt" 2> "output/$name.log"
            status=$?
            # checks that couldn't run here (SKIP <what> (<why>) in the output)
            skipped=$(sed -n 's/^SKIP //p' "output/$name.txt" | paste -sd ,)
            case $status in
                0) report "$name" "ok${skipped:+ (NOT checked: $skipped)}" ;;
                124) report "$name" "TIMED OUT, see $BUILD/output/$name.log" ;;
                *) report "$name" "FAILED, see $BUILD/output/$name.txt" ;;
            esac
            ;;
        index)
            [ $record = 1 ] && continue
            # the versions against the sources of SOURCES_BASE (default origin/master of the repository of the
            # sources, the published ones): an entry that changed since then needs a newer version (if the base is
            # there)
            base=$BUILD/tmp/sources-base
            rm -rf "$base" && mkdir -p "$base"
            base_ref=${SOURCES_BASE:-origin/master}
            base_args=()
            versions="versions NOT checked: no $base_ref in sources/"
            if git -C "$SOURCES_DIR" rev-parse -q --verify "$base_ref:index.yaml" > /dev/null; then
                if ! (set -o pipefail && git -C "$SOURCES_DIR" archive "$base_ref" | tar -x -C "$base"); then
                    report "$name" "FAILED, couldn't extract $base_ref of sources/"
                    continue
                fi
                base_args=("$base")
                versions="versions against $base_ref, $(git -C "$SOURCES_DIR" rev-parse --short "$base_ref")"
            elif [ -n "${SOURCES_BASE:-}" ]; then
                report "$name" "FAILED, no index.yaml at SOURCES_BASE=$base_ref in sources/"
                continue
            fi
            run_harness index "$SOURCES_DIR" "${base_args[@]}" > "output/$name.txt" 2> "output/$name.log"
            case $? in
                0) report "$name" "ok ($versions)" ;;
                124) report "$name" "TIMED OUT, see $BUILD/output/$name.log" ;;
                *) report "$name" "FAILED, see $BUILD/output/$name.txt" ;;
            esac
            ;;
        *-cases)
            # made up responses (tests/harness/cases.py) of what the sites rarely have, made again for every run
            # (tests/fixtures/ isn't in the repository); recording writes the golden output with them
            source=${name%-cases}
            no_pages=1 errors=
            [[ " $CASES_WITH_PAGES " = *" $source "* ]] && no_pages=
            [[ " $CASES_WITH_ERRORS " = *" $source "* ]] && errors=1
            python3 -I "$TESTS/harness/cases.py" "$source" "$TESTS/fixtures/$name" "$TESTS/picks/$name.txt" ||
                { report "$name" "cases.py FAILED"; continue; }
            if [ $record = 1 ]; then
                # the golden output stays as it was unless the run succeeds
                HARNESS_NO_PAGES=$no_pages HARNESS_REFETCH=1 run_harness --replay "$TESTS/fixtures/$name" \
                    --sources "$SOURCES_DIR" capture "$source" "$TESTS/picks/$name.txt" > "output/$name.txt" \
                    2> "output/$name.log"
                status=$?
                if [ $status = 0 ] || { [ -n "$errors" ] && [ $status = 1 ]; }; then
                    cp "output/$name.txt" "$TESTS/golden/$name.txt"
                    report "$name" ok
                else
                    report "$name" \
                        "recorded with errors (exit $status), the golden output stays, see $BUILD/output/$name.log"
                fi
                continue
            fi
            errors_expected=$errors HARNESS_NO_PAGES=$no_pages HARNESS_REFETCH=1 source_test "$name" capture \
                "$source" "$TESTS/picks/$name.txt"
            ;;
        *-list)
            source_test "$name" list "${name%-list}"
            ;;
        *)
            source_test "$name" capture "$name" "$TESTS/picks/$name.txt"
            ;;
    esac
done

exit $failed
