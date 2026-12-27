#!/bin/sh
# Fails if a commit is not on the main branch, or if the workflow ci was not green for it there.
#
#   sh scripts/check-release.sh OWNER/REPOSITORY COMMIT
set -eu
repository=$1
commit=$2

# Seen from main, a commit of main is behind it or the same.
place=$(gh api "repos/$repository/compare/main...$commit" --jq .status)
case $place in
identical | behind) ;;
*)
    echo "$commit is not on main ($place)" >&2
    exit 1
    ;;
esac

green=$(gh api "repos/$repository/actions/workflows/ci.yml/runs?head_sha=$commit&branch=main&event=push&status=success" \
    --jq .total_count)
if [ "$green" -eq 0 ]; then
    echo "the workflow ci has no green run for $commit on main" >&2
    exit 1
fi
echo "$commit is on main, and its checks have passed"
