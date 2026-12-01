#!/usr/bin/env bash
# Pre-release repo hygiene check -- run from the repo root before cutting
# a GitHub release/tag. Checks things a fresh clone would immediately
# notice: untracked clutter, oversized tracked files, obvious secrets,
# and (optionally, with --build) a clean compiler build.
#
# Exit code: 0 if every check passed, 1 if anything needs a look. Doesn't
# modify anything -- read-only, safe to run anytime.
#
# Usage: tools/release_check.sh [--build]
#
# PROPOSED, not implemented (2026-12-01, user wants to sit with this
# first before deciding): an opt-in --commit-and-push "message" mode
# that runs all the checks above and, only if they all pass, commits and
# pushes. Still something the user runs by hand each time, never
# something that fires on its own -- a push is a visible, shared-state
# action and should stay a deliberate choice in the moment, not an
# automatic consequence of a script exiting 0.

set -u
cd "$(git rev-parse --show-toplevel)" || exit 1

FAIL=0
LARGE_FILE_THRESHOLD_BYTES=$((5 * 1024 * 1024))  # 5 MiB -- flag, don't block; some
                                                   # tracked reference PDFs legitimately
                                                   # exceed this, this just surfaces them
                                                   # for a human glance before a release.

note()  { printf '  %s\n' "$1"; }
pass()  { printf '[PASS] %s\n' "$1"; }
warn()  { printf '[WARN] %s\n' "$1"; FAIL=1; }

echo "== JASE release check =="
echo

# ---- 1. Untracked files -----------------------------------------------
# A clean release shouldn't leave a new contributor staring at a messy
# `git status` right after cloning. This project's own convention is to
# track exactly what belongs in the repo and .gitignore everything else
# (reference-only research material, personal scratch files) -- see
# .gitignore's own comments for the reasoning behind each category.
untracked_count=$(git status --porcelain -uall | grep -c '^??')
if [ "$untracked_count" -eq 0 ]; then
	pass "No untracked files (git status is clean)"
else
	warn "$untracked_count untracked file(s) -- either .gitignore them or git add them"
	git status --porcelain -uall | grep '^??' | sed 's/^?? /  - /'
fi
echo

# ---- 2. Oversized tracked files -----------------------------------------
echo "Scanning tracked file sizes (flagging anything over $((LARGE_FILE_THRESHOLD_BYTES / 1024 / 1024)) MiB)..."
large_found=0
while IFS= read -r -d '' f; do
	size=$(stat -c%s -- "$f" 2>/dev/null || echo 0)
	if [ "$size" -gt "$LARGE_FILE_THRESHOLD_BYTES" ]; then
		note "$(printf '%7.1f MiB  %s' "$(echo "$size / 1048576" | bc -l)" "$f")"
		large_found=1
	fi
done < <(git ls-files -z)
if [ "$large_found" -eq 0 ]; then
	pass "No tracked file exceeds the size threshold"
else
	warn "Large tracked file(s) found above -- confirm each one is meant to ship (reference PDFs/scans are fine; a stray build artifact or disk image usually isn't)"
fi
echo

# ---- 3. Obvious secrets in tracked content -------------------------------
# Deliberately simple/conservative patterns (private key headers, AWS-
# shaped access key IDs, api_key=/password= literals) -- a real secret
# scanner this is not, just a last-glance net before a public push.
echo "Scanning tracked files for obvious secret patterns..."
secret_hits=$(git ls-files -z | xargs -0 grep -lIE \
	'(-----BEGIN (RSA|OPENSSH|EC|DSA|PGP) PRIVATE KEY-----|AKIA[0-9A-Z]{16}|api[_-]?key["'"'"']?[[:space:]]*[:=][[:space:]]*["'"'"'][A-Za-z0-9_-]{16,}|password["'"'"']?[[:space:]]*[:=][[:space:]]*["'"'"'][^"'"'"']{4,}["'"'"'])' \
	2>/dev/null)
if [ -z "$secret_hits" ]; then
	pass "No obvious secret patterns in tracked files"
else
	warn "Possible secret(s) found in:"
	printf '%s\n' "$secret_hits" | sed 's/^/  - /'
fi
echo

# ---- 4. Required top-level files ----------------------------------------
for f in LICENSE README.md .gitignore; do
	if git ls-files --error-unmatch "$f" >/dev/null 2>&1; then
		pass "$f is tracked"
	else
		warn "$f is missing or untracked"
	fi
done
echo

# ---- 5. Stray merge-conflict markers / editor backups in tracked files --
conflict_hits=$(git ls-files -z | xargs -0 grep -lE '^(<<<<<<<|=======|>>>>>>>)[[:space:]]' 2>/dev/null)
if [ -z "$conflict_hits" ]; then
	pass "No leftover merge-conflict markers in tracked files"
else
	warn "Merge-conflict markers found in:"
	printf '%s\n' "$conflict_hits" | sed 's/^/  - /'
fi
backup_hits=$(git ls-files | grep -E '\.(orig|rej|bak)$')
if [ -z "$backup_hits" ]; then
	pass "No tracked .orig/.rej/.bak editor backup files"
else
	warn "Tracked editor-backup file(s) found:"
	printf '%s\n' "$backup_hits" | sed 's/^/  - /'
fi
echo

# ---- 6. Optional: clean build --------------------------------------------
if [ "${1:-}" = "--build" ]; then
	echo "Building with -Wall -Wextra (--build requested)..."
	build_log=$(mktemp)
	if make clean >/dev/null 2>&1 && make -j"$(nproc)" CXXFLAGS="-std=c++17 -O2 -Wall -Wextra -MMD -MP" >"$build_log" 2>&1; then
		warnings=$(grep -c 'warning:' "$build_log")
		if [ "$warnings" -eq 0 ]; then
			pass "Build clean, zero warnings"
		else
			warn "Build succeeded but produced $warnings warning(s) -- see $build_log"
		fi
	else
		warn "Build FAILED -- see $build_log"
	fi
else
	note "(skipped build check -- pass --build to also compile with -Wall -Wextra)"
fi
echo

echo "== Summary =="
if [ "$FAIL" -eq 0 ]; then
	echo "All checks passed."
else
	echo "Some checks need a look (see [WARN] lines above)."
fi
exit "$FAIL"
