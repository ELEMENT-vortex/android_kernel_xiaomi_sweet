#!/usr/bin/env bash
# Download the AOSP prebuilts that this kernel needs. They are the same ones the
# Android Common Kernel android17-6.18 uses (kernel/manifest, main-kernel-2026),
# pinned to fixed commits. Only the needed folders are
# checked out (about 7 GB).
#
#   ./sweet/toolchain.sh            -> ~/.cache/sweet-toolchain
#   TOOLCHAIN=/path ./sweet/toolchain.sh
set -euo pipefail
D=${TOOLCHAIN:-$HOME/.cache/sweet-toolchain}
mkdir -p "$D"

# repo  folder  path-inside-the-repo  commit
get() {
	local repo=$1 dir=$2 path=$3 rev=$4
	if [ -e "$D/$dir/$path/.ok" ]; then
		echo "ok: $dir/$path"
		return
	fi
	echo "downloading $repo ($path)..."
	rm -rf "$D/$dir"
	git init -q "$D/$dir"
	git -C "$D/$dir" remote add origin "https://android.googlesource.com/$repo"
	git -C "$D/$dir" sparse-checkout set --no-cone "/$path/"
	git -C "$D/$dir" fetch -q --depth=1 --filter=blob:none origin "$rev"
	git -C "$D/$dir" checkout -q FETCH_HEAD
	touch "$D/$dir/$path/.ok"
}

get platform/prebuilts/clang/host/linux-x86     clang       clang-r596125  4a7d0a5e443c27d8f68fbd46abfab464e1355a69
get platform/prebuilts/rust-toolchain/linux-x86 rust        1.91.1.p4      bd37566402c8fca6bededdd4932cd33cc4baa3ab
get platform/prebuilts/clang-tools              clang-tools linux-x86      4155cb466dcd9b53c6f873829c53aa6f905449dd
get kernel/prebuilts/build-tools                build-tools linux_musl-x86 78af2daf5d9d36fc6e1ddb28ee0d7b6516709eb4

echo "toolchain ready in $D"
