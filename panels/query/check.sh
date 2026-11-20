#!/usr/bin/env bash
# check.sh -- run from Git Bash AFTER build.cmd. Runs the SDK harness --selftest on the query panel DLL
# against the tiny schema-17 databases. Prints the PASS/FAIL lines; exit 0 on pass, 1 on failure.
# SKQE_QUERY_FIXTURE_DIR=<dir> (optional, Windows path) also rewrites the results fixtures there.
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -W)"
SDK="C:/projects/skqe-panel-sdk"
TINY="C:/dbwork/panels/skqe-test-data/schema17"
H="$SDK/.build/bin/panel-harness.exe"
DLL="$HERE/.build/bin/skqe_panel_query.dll"
export QT_QPA_PLATFORM=offscreen
export SKQE_TEST_MODE=1
[ -f "$H" ] || { echo "FAIL: $H not built (SDK build.cmd)"; exit 1; }
[ -f "$DLL" ] || { echo "FAIL: $DLL not built - run build.cmd first"; exit 1; }
OUT="$(mktemp)"
"$H" --selftest --path plugins_db="$TINY/tiny_plugins.db" --path assets_db="$TINY/tiny_assets.db" "$DLL" > "$OUT" 2>&1
rc=$?
grep -E "^(PASS|FAIL|SELFTEST)" "$OUT"
rm -f "$OUT"
if [ "$rc" = 0 ]; then echo PASS; exit 0; fi
echo "FAIL (harness exit $rc)"
exit 1
