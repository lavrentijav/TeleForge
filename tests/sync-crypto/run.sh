#!/usr/bin/env bash
# Builds and runs the archive-key test inside the build container.
# Two devices are simulated with separate profile directories and processes.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
src=/usr/src/teleforge/Telegram/SourceFiles/tfc/features/sync/teleforge_sync_crypto.cpp
scratch="$(mktemp -d)"
trap 'rm -rf -- "$scratch"' EXIT
mkdir "$scratch/device-a" "$scratch/device-b" "$scratch/legacy"
cd "$scratch"
g++ -std=c++20 -fPIC -O1 -include "$here/stub/prefix.h" "$here/main.cpp" "$src" \
	-I"$here/stub" -I/usr/src/teleforge/Telegram/SourceFiles \
	-I/usr/local/include -I/usr/local/include/QtCore \
	-L/usr/local/lib -lQt6Core -lcrypto -lz -ldl -lrt -lpthread -lglib-2.0 -lpcre2-16 \
	-o tf-crypto-test
TF_TEST_DIR="$scratch/device-a" ./tf-crypto-test
TF_TEST_DIR="$scratch/device-a" ./tf-crypto-test device-write
TF_TEST_DIR="$scratch/device-a" ./tf-crypto-test device-restart
TF_TEST_DIR="$scratch/device-b" ./tf-crypto-test device-read
TF_TEST_DIR="$scratch/legacy" ./tf-crypto-test legacy
