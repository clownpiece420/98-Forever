#!/usr/bin/env bash
# scripts/make-release.sh - Build & checksum a complete 98-Forever GitHub Release
#
# Builds deploy.iso, Debian 13 ABI-matched .deb package (containing host binaries +
# deploy.iso + VERSION), generates SHA256SUMS.txt, and prints the exact 'gh release create'
# command to publish on GitHub Releases (consumed automatically by win98-updater!).
#
# Usage:
#   ./scripts/make-release.sh <version> [--native] [--with-installer-iso] [--publish] [--prerelease]
# Example:
#   ./scripts/make-release.sh 1.1.0 --native
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

VERSION="${1:-}"
if [[ -z "${VERSION}" || "${VERSION}" == -* ]]; then
  echo "Usage: $0 <version> [--native] [--with-installer-iso] [--publish] [--prerelease]" >&2
  echo "Example: $0 1.1.0" >&2
  exit 1
fi
shift
VERSION="${VERSION#v}"
if [[ ! "${VERSION}" =~ ^[0-9]+\.[0-9]+\.[0-9]+([~+-][0-9A-Za-z._+-]+)?$ ]]; then
  echo "ERROR: Invalid semantic/Debian version: ${VERSION}" >&2
  exit 1
fi

NATIVE_FLAG=()
BUILD_INSTALLER=0
DO_PUBLISH=0
PRERELEASE_FLAG=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --native)             NATIVE_FLAG=(--native); shift ;;
    --with-installer-iso) BUILD_INSTALLER=1; shift ;;
    --publish)            DO_PUBLISH=1; shift ;;
    --prerelease)         PRERELEASE_FLAG=(--prerelease); shift ;;
    *) echo "Unknown flag: $1" >&2; exit 1 ;;
  esac
done

REL_DIR="${REPO_ROOT}/appliance/out/release-v${VERSION}"
mkdir -p "${REL_DIR}"

echo "=== [1/4] Checking repository tests & hygiene ==="
make -C "${REPO_ROOT}" check

echo "=== [2/4] Updating WIN98_APPLIANCE_VERSION -> ${VERSION} ==="
sed -i "s/^WIN98_APPLIANCE_VERSION=.*/WIN98_APPLIANCE_VERSION=\"\${WIN98_APPLIANCE_VERSION:-${VERSION}}\"/" \
  "${REPO_ROOT}/appliance/lib/install-host-stack.sh"

echo "=== [3/4] Staging deploy.iso & building win98-virtio-appliance_${VERSION}_amd64.deb ==="
if [[ ! -f "${REPO_ROOT}/images/deploy.iso" ]]; then
  make -C "${REPO_ROOT}" deploy-iso
fi
cp -f "${REPO_ROOT}/images/deploy.iso" "${REL_DIR}/deploy.iso"

DEB_PATH="${REL_DIR}/win98-virtio-appliance_${VERSION}_amd64.deb"
if [[ "${#NATIVE_FLAG[@]}" -gt 0 ]]; then
  bash "${REPO_ROOT}/appliance/build-deb.sh" --native --version "${VERSION}" \
    --deploy-iso "${REL_DIR}/deploy.iso" --out "${DEB_PATH}"
else
  sudo bash "${REPO_ROOT}/appliance/build-deb.sh" --version "${VERSION}" \
    --deploy-iso "${REL_DIR}/deploy.iso" --out "${DEB_PATH}"
fi

ASSETS=("${DEB_PATH}" "${REL_DIR}/deploy.iso")
if [[ "${BUILD_INSTALLER}" == "1" ]]; then
  INST_ISO="${REL_DIR}/win98-debian-installer.iso"
  sudo bash "${REPO_ROOT}/appliance/build-installer-iso.sh" --deb "${DEB_PATH}" --out "${INST_ISO}"
  ASSETS+=("${INST_ISO}")
fi

echo "=== [4/4] Generating SHA256SUMS.txt ==="
(
  cd "${REL_DIR}"
  sha256sum $(for a in "${ASSETS[@]}"; do basename "$a"; done) > SHA256SUMS.txt
)
cat "${REL_DIR}/SHA256SUMS.txt"

echo ""
echo "=== Release artifacts ready in ${REL_DIR} ==="
if [[ "${DO_PUBLISH}" == "1" ]]; then
  command -v gh >/dev/null 2>&1 || { echo "ERROR: gh CLI not found" >&2; exit 1; }
  gh release create "v${VERSION}" \
    "${ASSETS[@]}" "${REL_DIR}/SHA256SUMS.txt" \
    --title "98-Forever v${VERSION}" \
    --generate-notes "${PRERELEASE_FLAG[@]}"
else
  echo "To publish to GitHub Releases:"
  echo "  git tag -a v${VERSION} -m '98-Forever v${VERSION}' && git push origin v${VERSION}"
  echo "  gh release create v${VERSION} ${REL_DIR}/win98-virtio-appliance_${VERSION}_amd64.deb ${REL_DIR}/deploy.iso ${REL_DIR}/SHA256SUMS.txt --title '98-Forever v${VERSION}' --generate-notes ${PRERELEASE_FLAG[*]:-}"
fi
