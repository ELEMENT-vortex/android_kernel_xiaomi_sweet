#!/usr/bin/env bash
# Copy the Adreno 618 firmware from a sweet running any Android ROM (root
# needed) into sweet/firmware/. The files belong to Qualcomm and Xiaomi and
# are not part of this repository. Without a phone, take them from the
# vendor image of a sweet ROM (/vendor/firmware).
set -euo pipefail
D=${FIRMWARE:-$(cd "$(dirname "$0")" && pwd)/firmware}
mkdir -p "$D"
for f in a615_zap.b00 a615_zap.b01 a615_zap.b02 a615_zap.elf a615_zap.mdt a618_gmu.bin a630_sqe.fw; do
	adb exec-out "su -c 'cat /vendor/firmware/$f'" > "$D/$f"
	[ -s "$D/$f" ] || { echo "could not read /vendor/firmware/$f" >&2; exit 1; }
	echo "$f"
done
echo "firmware copied to $D"
