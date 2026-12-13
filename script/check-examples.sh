#!/usr/bin/env bash
# Validate the example configs in examples/ against this checkout instead of GitHub.
# The examples load the components (and the ReSpeaker Lite base package) from
# github://remcom/esphome-component; here they are pointed at the local components/,
# the local base file and the local XMOS firmware, with secrets from secrets.yaml.example.
#
#   script/check-examples.sh            # esphome config
#   script/check-examples.sh compile    # esphome compile (slow)
set -euo pipefail
cd "$(dirname "$0")/.."
repo=$(pwd)
command=${1:-config}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# --- ReSpeaker Lite -----------------------------------------------------------
src=examples/respeaker_lite
dst="$work/respeaker_lite"
mkdir -p "$dst"
cp "$src/respeaker-lite-base.yaml" "$src/respeaker-lite.yaml" "$dst/"
cp "$src/secrets.yaml.example" "$dst/secrets.yaml"
# A fixed, valid 32-byte base64 key (not all zeros): the example's placeholder is not one
sed -i.bak 's|^api_encryption_key:.*|api_encryption_key: "ZXNwaG9tZS1jb21wb25lbnQtZXhhbXBsZS1jaGVjayE="|' "$dst/secrets.yaml"

python3 - "$dst" "$repo" <<'EOF'
import pathlib
import sys

dst = pathlib.Path(sys.argv[1])
repo = pathlib.Path(sys.argv[2])


def replace(path: pathlib.Path, old: str, new: str) -> None:
    text = path.read_text()
    if old not in text:
        sys.exit(f"{path.name}: expected to find {old!r}; update script/check-examples.sh")
    path.write_text(text.replace(old, new))


base = dst / "respeaker-lite-base.yaml"
replace(
    base,
    "  - source: github://remcom/esphome-component@${esphome_component_ref}\n",
    f"  - source:\n      type: local\n      path: {repo / 'components'}\n",
)
replace(
    base,
    "    url: ${xmos_firmware_url}\n",
    f"    path: {repo / 'firmware/respeaker_lite/respeaker_lite_i2s_dfu_firmware_48k_v1.1.0.bin'}\n",
)
replace(
    dst / "respeaker-lite.yaml",
    "  respeaker_lite: github://remcom/esphome-component/examples/respeaker_lite/respeaker-lite-base.yaml@main\n",
    "  respeaker_lite: !include respeaker-lite-base.yaml\n",
)
EOF

echo "=== $src/respeaker-lite.yaml (esphome $command)"
esphome "$command" "$dst/respeaker-lite.yaml" > "$work/output.log" 2>&1 || {
  cat "$work/output.log"
  exit 1
}
grep -E "WARNING|Configuration is valid|Successfully compiled" "$work/output.log" || true
