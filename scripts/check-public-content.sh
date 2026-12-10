#!/usr/bin/env bash
# Fails if tracked files contain content that must not be published:
# personal email addresses, local absolute paths, credentials or private keys.
#
# Extra private terms (extended regular expressions, one per line, `#` starts
# a comment) are read from:
#   - the file named by TUREEN_PRIVATE_TERMS, which should live outside the
#     repository so the terms themselves are never committed;
#   - .public-content-denylist at the repository root, which is git-ignored.
#
# Usage:
#   scripts/check-public-content.sh            # tracked and untracked files
#   scripts/check-public-content.sh --history  # also every commit reachable
#                                              # from HEAD: diffs and messages
set -euo pipefail

cd "$(dirname "$0")/.."

history=0
case "${1:-}" in
  "") ;;
  --history) history=1 ;;
  *) echo "usage: $0 [--history]" >&2; exit 2 ;;
esac

# Tracked plus staged/untracked-but-not-ignored files; license texts excluded.
mapfile -t files < <(git ls-files --cached --others --exclude-standard | grep -vE '^(LICENSE-APACHE|\.public-content-denylist)$')

status=0
report() {
  local label="$1" hits="$2"
  if [[ -n "$hits" ]]; then
    echo "::error::$label"
    echo "$hits" | head -n 50
    status=1
  fi
}

check() {
  local label="$1" pattern="$2"; shift 2
  local -a targets=("${files[@]}")
  [[ $# -gt 0 ]] && targets=("$@")
  local hits
  local rc=0
  hits=$(printf '%s\0' "${targets[@]}" | xargs -0 grep -nIE -- "$pattern") || rc=$?
  # grep exits 1 for "no match"; xargs reports 123 for that. Anything else is an error.
  if [[ $rc -ne 0 && $rc -ne 1 && $rc -ne 123 ]]; then
    echo "::error::check failed to run: $label (exit $rc)"; status=1; return
  fi
  report "$label" "$hits"
}

# Email addresses, except project placeholders and well-known no-reply forms.
email_re='[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}'
email_ok='@(tureen\.dev|tureen\.invalid|([a-z0-9-]+\.)*example\.(com|org|net)|users\.noreply\.github\.com)$|noreply@|git@github\.com'
emails=$(printf '%s\0' "${files[@]}" | xargs -0 grep -noIE "$email_re" 2>/dev/null \
  | grep -vE "$email_ok" || true)
report "Email addresses found" "$emails"

# The bracket keeps this script from matching its own pattern.
path_re='(/hom[e]/[a-z_][a-z0-9_-]*/|/User[s]/[A-Za-z]|C:\\User[s]\\)'
cred_re='(^|[^A-Za-z0-9_-])(gh[pousr]_[A-Za-z0-9]{30,}|github_pat_[A-Za-z0-9_]{30,}|sk-[A-Za-z0-9_-]{30,}|AKIA[0-9A-Z]{16}|xox[baprs]-[A-Za-z0-9-]{10,}|AIza[0-9A-Za-z_-]{35})'
key_re='-----BEGIN ([A-Z]+ )?PRIVATE KEY-----'
check "Local absolute paths" "$path_re"
check "Possible credentials" "$cred_re"
check "Private keys" "$key_re"

# Private terms from the external list and the local denylist.
terms=()
load_terms() {
  local file="$1" term
  [[ -f "$file" ]] || return 0
  while IFS= read -r term || [[ -n "$term" ]]; do
    [[ -z "$term" || "$term" == \#* ]] && continue
    terms+=("$term")
  done < "$file"
}
if [[ -n "${TUREEN_PRIVATE_TERMS:-}" ]]; then
  if [[ ! -f "$TUREEN_PRIVATE_TERMS" ]]; then
    echo "::error::TUREEN_PRIVATE_TERMS is set but is not a readable file"; exit 2
  fi
  load_terms "$TUREEN_PRIVATE_TERMS"
fi
load_terms .public-content-denylist
n=0
for term in "${terms[@]}"; do
  # Hits are printed, the term itself is not, so CI logs do not repeat it.
  check "Denylisted term #$(( ++n ))" "$term"
done

if [[ $history -eq 1 ]]; then
  # Added or removed lines and commit metadata of every reachable commit.
  # The diff marker is dropped so `+@name` is not read as an address.
  log=$(git log -p --no-color --format='commit %H%nAuthor: %an <%ae>%nCommitter: %cn <%ce>%n%n%B' HEAD \
    | sed -E 's/^[+-]//')
  log_hits() { grep -nE -- "$1" <<<"$log" | head -n 20 || true; }
  report "History: email addresses" "$(grep -noE "$email_re" <<<"$log" | grep -vE "$email_ok" || true)"
  report "History: local absolute paths" "$(log_hits "$path_re")"
  report "History: possible credentials" "$(log_hits "$cred_re")"
  report "History: private keys" "$(log_hits "$key_re")"
  n=0
  for term in "${terms[@]}"; do
    report "History: denylisted term #$(( ++n ))" "$(log_hits "$term")"
  done
fi

if [[ $status -eq 0 ]]; then
  scope="${#files[@]} files, ${#terms[@]} private terms"
  [[ $history -eq 1 ]] && scope+=", $(git rev-list --count HEAD) commits"
  echo "public-content check passed ($scope)"
fi
exit $status
