#!/usr/bin/env bash
# Validate the example configs in examples/ against this checkout instead of GitHub.
# The examples load the components (and the ReSpeaker Lite base package) from
# github://remcom/esphome-component; here they are pointed at the local components/,
# the local base file and the local XMOS firmware, with dummy secrets.
#
#   script/check-examples.sh            # esphome config
#   script/check-examples.sh compile    # esphome compile (slow)
set -euo pipefail
cd "$(dirname "$0")/.."
repo=$(pwd)
command=${1:-config}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp -R examples/. "$work/"

python3 - "$work" "$repo" <<'EOF'
import pathlib
import re
import sys

work = pathlib.Path(sys.argv[1])
repo = pathlib.Path(sys.argv[2])
SECRETS = """\
wifi_ssid: "MyNetwork"
wifi_password: "MyPassword"
fallback_ap_password: "MyFallbackPassword"
api_encryption_key: "ZXNwaG9tZS1jb21wb25lbnQtZXhhbXBsZS1jaGVjayE="
immich_api_key: "TestApiKey123"
"""


def replace(path: pathlib.Path, pattern: str, new: str) -> None:
    text, count = re.subn(pattern, lambda _: new, path.read_text(), flags=re.MULTILINE)
    if count != 1:
        sys.exit(f"{path.name}: expected one match of {pattern!r}, found {count}")
    path.write_text(text)


for directory in work.iterdir():
    (directory / "secrets.yaml").write_text(SECRETS)

respeaker = work / "respeaker_lite"
replace(
    respeaker / "respeaker-lite.yaml",
    r"github://remcom/esphome-component/examples/respeaker_lite/respeaker-lite-base\.yaml@\S+$",
    "!include respeaker-lite-base.yaml",
)
replace(
    respeaker / "respeaker-lite-base.yaml",
    r"^    url: \$\{xmos_firmware_url\}$",
    f"    path: {repo / 'firmware/respeaker_lite/respeaker_lite_i2s_dfu_firmware_48k_v1.1.0.bin'}",
)
for config in work.glob("*/*.yaml"):
    if config.name not in ("secrets.yaml", "respeaker-lite.yaml"):
        replace(
            config,
            r"^  - source: github://remcom/esphome-component@\S+$",
            f"  - source:\n      type: local\n      path: {repo / 'components'}",
        )
EOF

status=0
for config in "$work"/*/*.yaml; do
  case "$(basename "$config")" in
    secrets.yaml | *-base.yaml) continue ;;
  esac
  echo "=== examples/${config#"$work"/} (esphome $command)"
  if esphome "$command" "$config" > "$work/output.log" 2>&1; then
    grep -E "WARNING|Configuration is valid|Successfully compiled" "$work/output.log" || true
  else
    cat "$work/output.log"
    status=1
  fi
done
exit $status
