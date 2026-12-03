#!/usr/bin/env bash
# The legacy GitHub Releases publisher is retired. Publishing from arbitrary
# local artifacts would bypass the signed Pages workflow's release checks.
set -euo pipefail

echo 'Use the Publish Pacman Repo GitHub Actions workflow for a published browser release.'
echo 'It verifies SHA-256, builds only dalinira, and signs the package and repository.'
if [[ ${1:-} == --help || ${1:-} == -h ]]; then
  exit 0
fi
exit 2
