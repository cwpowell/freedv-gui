#!/bin/sh
#
# release.sh NUMBER  -- commit, and make a public release of this fork. It is used like the ones of k3panel and
# FT-991a-Companion:
#
#     sh release.sh            # asks for the number, and suggests the next one
#     sh release.sh 2          # makes 3.0.0-NK8O.2
#
# You work on the branch tci. This sets FREEDV_VERSION_TAG in CMakeLists.txt, commits what you have changed, pushes tci,
# and pushes the tag v3.0.0-NK8O.2. The tag makes GitHub build FreeDV for macOS, Linux and Windows
# (.github/workflows/nk8o-release.yml) and publish the release, with docs/release-notes-NK8O.md as its text. If one of the
# builds fails, nothing is published: "Re-run failed jobs" on its page if it was a hiccup at GitHub, or correct it here and
# release the next number.
#
# It differs from the other two in this: main is called w2mws here, belongs to W2MWS's version, and is left alone.
#
# It stops, and changes nothing, if you are not on tci, if that number has been released, or if tci on GitHub has something
# that you have not.
set -eu

cd "$(git rev-parse --show-toplevel)"
BRANCH=tci
FILE=CMakeLists.txt
NOTES=docs/release-notes-NK8O.md

branch="$(git rev-parse --abbrev-ref HEAD)"
[ "$branch" = "$BRANCH" ] || { echo "error: on '$branch', expected $BRANCH (git checkout $BRANCH)" >&2; exit 1; }
BASE="$(sed -n 's/^set(PROJECT_VERSION \([0-9.]*\)).*/\1/p' "$FILE")"
NOW="$(sed -n 's/^ *set(FREEDV_VERSION_TAG "NK8O\.\([0-9]*\)").*/\1/p' "$FILE")"
[ -n "$BASE" ] && [ -n "$NOW" ] || { echo "error: no version found in $FILE" >&2; exit 1; }

echo ">> fetching origin"
git fetch origin --tags -q
released() { git rev-parse -q --verify "refs/tags/v$BASE-NK8O.$1" >/dev/null 2>&1; }

NUMBER="${1:-}"
if [ -z "$NUMBER" ]; then
  NEXT="$NOW"
  while released "$NEXT"; do NEXT=$((NEXT + 1)); done
  printf 'FreeDV %s-NK8O. which number? [%s]: ' "$BASE" "$NEXT"
  read -r NUMBER
  NUMBER="${NUMBER:-$NEXT}"
fi
NUMBER="${NUMBER##*NK8O.}"                    # v3.0.0-NK8O.2 and NK8O.2 are understood too
case "$NUMBER" in
  ''|*[!0-9]*|0*) echo "error: '$NUMBER' is not a number such as 2" >&2; exit 2 ;;
esac
TAG="v$BASE-NK8O.$NUMBER"

if released "$NUMBER"; then
  echo "error: $TAG has been released already -- use a higher number" >&2; exit 1
fi
if [ "$(git rev-list --count "origin/$BRANCH" --not "$BRANCH")" != "0" ]; then
  echo "error: $BRANCH on GitHub has commits that are not here. Bring them in first (git pull), then run this again." >&2
  exit 1
fi

# New files are not added unasked: FreeDV's builds leave a lot behind.
NEW="$(git ls-files --others --exclude-standard)"
ADD=no
if [ -n "$NEW" ]; then
  echo ">> these files are new to git:"
  printf '%s\n' "$NEW" | head -20 | sed 's/^/     /'
  COUNT="$(printf '%s\n' "$NEW" | wc -l | tr -d ' ')"
  [ "$COUNT" -le 20 ] || echo "     ... $COUNT in all"
  printf '   Put them in the release too? y, n (leave them out), or q (stop) [n]: '
  read -r ADD
  case "$ADD" in [qQ]*) echo "stopped; nothing was changed"; exit 1 ;; esac
fi

if [ "$NOW" != "$NUMBER" ]; then
  echo ">> setting FREEDV_VERSION_TAG \"NK8O.$NUMBER\""
  perl -i -pe "s/^(\\s*set\\(FREEDV_VERSION_TAG \"NK8O\\.)[0-9]+(\"\\))/\${1}$NUMBER\${2}/" "$FILE"
fi
grep -n "set(FREEDV_VERSION_TAG \"NK8O.$NUMBER\")" "$FILE" || { echo "error: could not set the version in $FILE" >&2; exit 1; }

git add -u
case "$ADD" in [yY]*) git add -A ;; esac
if ! git diff --cached --quiet; then
  echo ">> committing on $BRANCH:"
  git diff --cached --name-status | sed 's/^/     /'
  git commit -q -m "Release $BASE-NK8O.$NUMBER"
else
  echo ">> nothing new to commit"
fi

echo ">> pushing $BRANCH"
git push origin "$BRANCH"
echo ">> pushing the tag $TAG (this starts the build and the release)"
git tag "$TAG"
git push origin "$TAG"

echo
echo ">> done. The build can take an hour or more. Watch \"NK8O release\" at:"
echo "     https://github.com/cwpowell/freedv-gui/actions"
echo ">> the release will appear, with the text of $NOTES, at:"
echo "     https://github.com/cwpowell/freedv-gui/releases/tag/$TAG"
