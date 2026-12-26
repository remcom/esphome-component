#!/usr/bin/env bash
# Point the installation snippets in README.md, docs/ and examples/ at a release tag.
# Run it before tagging, commit the result and tag that commit:
#
#   script/set-release.sh 2026.12.1
set -euo pipefail
cd "$(dirname "$0")/.."
version=${1:?usage: script/set-release.sh <version>}
[[ "$version" =~ ^[0-9]{4}\.[0-9]{1,2}\.[0-9]+$ ]] || { echo "Not a release version: $version" >&2; exit 1; }
grep -q "^## $version" CHANGELOG.md || { echo "CHANGELOG.md has no section for $version" >&2; exit 1; }

ref='(main|[0-9]{4}\.[0-9]{1,2}\.[0-9]+)'
files=(README.md docs/*.md examples/*/*.yaml)
sed -i.bak -E \
  -e "s#^( *ref: )$ref\$#\\1$version#" \
  -e "s#(github://remcom/esphome-component[A-Za-z0-9_./-]*@)$ref\$#\\1$version#" \
  -e "s#(remcom/esphome-component/raw/)$ref/#\\1$version/#" \
  -e "s#^( *esphome_component_ref: )$ref\$#\\1$version#" \
  "${files[@]}"
for file in "${files[@]}"; do rm -f "$file.bak"; done
grep -nE "remcom/esphome-component.*@main|raw/main/|: main$" "${files[@]}" && { echo "Still on main, see above" >&2; exit 1; }
echo "Snippets point at $version"
