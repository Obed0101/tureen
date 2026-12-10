#!/usr/bin/env bash
# Creates the repository labels from .github/labels.yml and one issue per
# draft in .github/help-wanted/*.md, using the GitHub CLI.
#
# Maintainers only. Without --apply the script prints what it would do and
# changes nothing. Existing labels are updated; an issue is skipped when an
# issue with the same title already exists (open or closed).
#
# Usage: scripts/create-help-wanted-issues.sh [--apply] [--repo OWNER/NAME]
#        [--labels-only | --issues-only]
set -euo pipefail

cd "$(dirname "$0")/.."

apply=0 repo="" do_labels=1 do_issues=1
while [[ $# -gt 0 ]]; do
  case "$1" in
    --apply) apply=1 ;;
    --repo) repo="${2:?--repo needs OWNER/NAME}"; shift ;;
    --labels-only) do_issues=0 ;;
    --issues-only) do_labels=0 ;;
    -h|--help) sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
  shift
done

if [[ $apply -eq 1 ]]; then
  command -v gh >/dev/null || { echo "gh (GitHub CLI) is required" >&2; exit 2; }
  gh auth status >/dev/null 2>&1 || { echo "run 'gh auth login' first" >&2; exit 2; }
  [[ -n "$repo" ]] || repo=$(gh repo view --json nameWithOwner --jq .nameWithOwner)
else
  [[ -n "$repo" ]] || repo="OWNER/NAME"
  echo "dry run for $repo; pass --apply to make changes"
fi
[[ "$repo" =~ ^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$ ]] || { echo "invalid repository: $repo" >&2; exit 2; }

run() {
  if [[ $apply -eq 1 ]]; then "$@"; else printf 'would run:'; printf ' %q' "$@"; echo; fi
}

# Labels: a flat list of name/color/description entries (see labels.yml).
if [[ $do_labels -eq 1 ]]; then
  while IFS=$'\t' read -r name color desc; do
    [[ "$color" =~ ^[0-9a-fA-F]{6}$ ]] || { echo "bad color for label $name" >&2; exit 1; }
    run gh label create "$name" --repo "$repo" --color "$color" --description "$desc" --force
  done < <(awk '
    function val(s) { sub(/^[^:]*:[ \t]*/, "", s); gsub(/^"|"$/, "", s); return s }
    /^- name:/ { if (n != "") print n "\t" c "\t" d; n = val($0); c = ""; d = "" }
    /^  color:/ { c = val($0) }
    /^  description:/ { d = val($0) }
    END { if (n != "") print n "\t" c "\t" d }
  ' .github/labels.yml)
fi

# Issues: each draft starts with a front matter block holding title and labels.
if [[ $do_issues -eq 1 ]]; then
  existing=""
  if [[ $apply -eq 1 ]]; then
    existing=$(gh issue list --repo "$repo" --state all --limit 1000 --json title --jq '.[].title')
  fi
  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  for draft in .github/help-wanted/*.md; do
    title=$(awk 'NR==1 && $0!="---" {exit} NR>1 && $0=="---" {exit} /^title:/ {sub(/^title:[ \t]*/, ""); gsub(/^"|"$/, ""); print}' "$draft")
    labels=$(awk 'NR==1 && $0!="---" {exit} NR>1 && $0=="---" {exit} /^labels:/ {sub(/^labels:[ \t]*/, ""); gsub(/^"|"$/, ""); print}' "$draft")
    [[ -n "$title" && -n "$labels" ]] || { echo "missing title or labels in $draft" >&2; exit 1; }
    if [[ -n "$existing" ]] && grep -qxF -- "$title" <<<"$existing"; then
      echo "skip (exists): $title"; continue
    fi
    body="$tmp/$(basename "$draft")"
    # Drop the front matter; turn repository-relative links into absolute
    # links, because relative links do not resolve inside issues.
    awk 'NR==1 && $0=="---" {fm=1; next} fm && $0=="---" {fm=0; next} !fm' "$draft" |
      sed -E "s#\]\(\.\./\.\./#](https://github.com/$repo/blob/main/#g; s#\]\(\.\./#](https://github.com/$repo/blob/main/.github/#g" >"$body"
    args=(gh issue create --repo "$repo" --title "$title" --body-file "$body")
    IFS=',' read -ra parts <<<"$labels"
    for l in "${parts[@]}"; do
      l="${l#"${l%%[![:space:]]*}"}"; l="${l%"${l##*[![:space:]]}"}"
      args+=(--label "$l")
    done
    run "${args[@]}"
  done
fi
