#!/usr/bin/env bash
# Builds Bazaar's Flatpak from this checkout and, with UPLOAD=1, uploads it
# as a bundle to s3://<bucket>/flatpak/incoming/, where
# quine-global/flatpak-repo's publish workflow picks it up, signs it into
# Quine Linux's Flatpak repo (flatpak.quineglobal.com) and uploads that.
# Quine Linux preinstalls Bazaar ("Central Package" in its menu) from there
# (quine-linux: overlay/etc/flatpak/preinstall.d/bazaar.preinstall),
# instead of Flathub's build.
#
# Run by .forgejo/workflows/flatpak.yml, once per architecture. On the
# runner it only starts a Fedora container: flatpak-builder needs to run
# privileged (bubblewrap), and the GNOME SDK (shared with KeyMaker's and
# Quple's builds) and build cache live under /var/cache/quine-flatpak/ so
# the next run doesn't download them again. Not in podman volumes: those
# sit on the containers disk, which on runner-arm64-linux (49 GB) the
# quine-linux live ISO build needs whole (2026-11-21). /var/cache is on
# the root disk.
#
# Environment: UPLOAD (1 to upload); MINIO_ENDPOINT, MINIO_BUCKET,
# MINIO_ACCESS_KEY, MINIO_SECRET_KEY (needed only to upload); GITHUB_SHA
# (the commit, for the bundle's name).
set -euo pipefail

UPLOAD="${UPLOAD:-0}"
if [ "$UPLOAD" = 1 ]; then
  : "${MINIO_ACCESS_KEY:?}" "${MINIO_SECRET_KEY:?}" "${MINIO_ENDPOINT:?}" "${MINIO_BUCKET:?}"
fi

cache=/var/cache/quine-flatpak

# The architecture to build: the job's FLATPAK_ARCH, or the host's own.
# The aarch64 job runs on runner-arm64-linux, natively: under QEMU's
# user-mode emulation (runner-arm64-linux-emulated, tried 2026-12-19)
# bubblewrap can't make its namespaces, so flatpak-builder fails. The
# container is still asked for by platform. Each architecture has its own
# build cache; the SDK installation holds both.
arch=${FLATPAK_ARCH:-$(uname -m)}
case $arch in
  x86_64) platform=linux/amd64 ;;
  aarch64) platform=linux/arm64 ;;
  *)
    echo "unknown architecture: $arch" >&2
    exit 1
    ;;
esac
mkdir -p "$cache/sdk" "$cache/bazaar-$arch"

# Keep the caches under $cap GB (they once filled runner-arm64-linux's
# disk): drop other apps' build caches, least recently used first, but
# none used in the last two hours, which may be a running build's. Not
# the SDK installation, which every build shares.
cap=${FLATPAK_CACHE_CAP_GB:-30}
own="$cache/bazaar-$arch"
touch "$own"
while used=$(du -s -BG "$cache" | cut -f1 | tr -d G) && [ "$used" -gt "$cap" ]; do
  old=$(find "$cache" -mindepth 1 -maxdepth 1 -type d ! -name sdk ! -path "$own" \
    -mmin +120 -printf '%T@ %p\n' | sort -n | head -1 | cut -d' ' -f2-)
  if [ -z "$old" ]; then
    echo "Flatpak caches at ${used}G, over ${cap}G, with nothing to drop" >&2
    break
  fi
  echo "Flatpak caches at ${used}G, over ${cap}G: removing $old"
  rm -rf "$old"
done

exec podman run --rm --privileged --platform "$platform" \
  -v "$PWD":/src:ro \
  -v "$cache/sdk":/var/lib/flatpak \
  -v "$cache/bazaar-$arch":/cache \
  -e UPLOAD="$UPLOAD" \
  -e COMMIT="${GITHUB_SHA:-unknown}" \
  -e RCLONE_CONFIG_STORE_TYPE=s3 \
  -e RCLONE_CONFIG_STORE_PROVIDER=Minio \
  -e RCLONE_CONFIG_STORE_ENDPOINT="${MINIO_ENDPOINT:-}" \
  -e RCLONE_CONFIG_STORE_ACCESS_KEY_ID="${MINIO_ACCESS_KEY:-}" \
  -e RCLONE_CONFIG_STORE_SECRET_ACCESS_KEY="${MINIO_SECRET_KEY:-}" \
  -e INCOMING="store:${MINIO_BUCKET:-}/flatpak/incoming" \
  quay.io/fedora/fedora:latest \
  bash /src/.forgejo/flatpak-build-in-container.sh
