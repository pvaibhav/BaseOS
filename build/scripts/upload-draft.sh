#!/bin/sh
# Called by build-all.sh only after local release verification.
set -eu
. build/tools/common.sh
sums="${1:?missing verified checksums}"
tag="v$BASEOS_VERSION"
revision="$(git rev-parse --verify HEAD)"
status="$(git status --porcelain --untracked-files=normal)"
[ -z "$status" ] && [ "$(git rev-parse --verify "refs/tags/$tag^{commit}")" = "$revision" ] ||
  { echo "Draft uploads require a clean checkout at $tag" >&2; exit 1; }

# Never create a release or modify a published one. Read the REST digest
# directly because gh versions differ in the asset fields they display.
draft_id() {
  gh release view "$tag" --json databaseId,isDraft,tagName \
    --jq 'select(.isDraft) | [.databaseId,.tagName] | @tsv'
}

draft="$(draft_id)"
id="$(printf '%s\n' "$draft" | cut -f1)"
case "$id" in ''|*[!0-9]*) echo "Expected an existing draft for $tag" >&2; exit 1 ;; esac
[ "$(printf '%s\n' "$draft" | cut -f2)" = "$tag" ] || exit 1

check_draft() {
  current="$(draft_id)"
  remote="$(gh api "repos/{owner}/{repo}/commits/$tag" --jq .sha)"
  [ "$current" = "$draft" ] && [ "$remote" = "$revision" ] ||
    { echo "Draft or remote tag changed" >&2; exit 1; }
}

assets() {
  gh api --paginate "repos/{owner}/{repo}/releases/$id/assets" \
    --jq '.[] | [.name, (.digest // "unknown")] | @tsv'
}

check_draft
remote_assets="$(assets)"
while read -r sha name; do
  target="${name#baseos-}"
  path="work/${target%%-*}/$name"
  remote_hash="$(printf '%s\n' "$remote_assets" | awk -v n="$name" '$1==n {print $2}')"
  case "$remote_hash" in
    "sha256:$sha") echo "Verified $name"; continue ;;
    '') set -- ;;
    sha256:*)
      printf '%s\n' "$remote_hash" | grep -Eq '^sha256:[0-9a-f]{64}$' ||
        { echo "Invalid digest for $name" >&2; exit 1; }
      set -- --clobber ;;
    *) echo "Cannot verify existing asset $name" >&2; exit 1 ;;
  esac
  check_draft
  [ "$(baseos_sha256_file "$path")" = "$sha" ] || { echo "Changed file $name" >&2; exit 1; }
  start="$(date +%s)"
  gh release upload "$tag" "$path" "$@" </dev/null
  echo "elapsed=$(( $(date +%s) - start ))s uploaded $name"
done < "$sums"

check_draft
remote_assets="$(assets)"
while read -r sha name; do
  printf '%s\n' "$remote_assets" | awk -v n="$name" -v d="sha256:$sha" \
    '$1==n && $2==d {found=1} END {exit !found}' ||
    { echo "Remote checksum mismatch for $name" >&2; exit 1; }
done < "$sums"
echo "All assets verified on draft $tag"
