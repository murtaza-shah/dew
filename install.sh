#!/bin/sh
# Install dew (+ dew-ts Tree-sitter sidecar + dew-vm pure VM)
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/murtaza-shah/dew/main/install.sh | sh
#   DEW_VERSION=v0.0.30 DEW_INSTALL_DIR=/usr/local/bin sh install.sh
set -eu

REPO="${DEW_REPO:-murtaza-shah/dew}"
INSTALL_DIR="${DEW_INSTALL_DIR:-$HOME/.local/bin}"
VERSION="${DEW_VERSION:-latest}"

need_cmd() {
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "dew install: required command '$1' not found" >&2
        exit 1
    fi
}

need_cmd curl
need_cmd tar
need_cmd uname

OS="$(uname -s)"
ARCH="$(uname -m)"

case "${OS}:${ARCH}" in
    Darwin:arm64|Darwin:aarch64)
        TARGET="macos-arm64"
        ;;
    Linux:x86_64|Linux:amd64)
        TARGET="linux-amd64"
        ;;
    Linux:aarch64|Linux:arm64)
        TARGET="linux-arm64"
        ;;
    *)
        echo "dew install: unsupported platform '${OS}/${ARCH}' (supported: macos-arm64, linux-amd64, linux-arm64)" >&2
        exit 1
        ;;
esac

if [ "${VERSION}" = "latest" ]; then
    FINAL_URL="$(curl -fsSLI -o /dev/null -w '%{url_effective}' "https://github.com/${REPO}/releases/latest")"
    VERSION="${FINAL_URL##*/}"
    if [ -z "${VERSION}" ] || [ "${VERSION}" = "releases" ] || [ "${VERSION}" = "latest" ]; then
        echo "dew install: could not resolve latest release tag for ${REPO}" >&2
        exit 1
    fi
fi

ARCHIVE="dew-${VERSION}-${TARGET}.tar.gz"
BASE_URL="https://github.com/${REPO}/releases/download/${VERSION}"

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT INT TERM

echo "Downloading ${ARCHIVE} (${VERSION})..."
curl -fL --retry 3 "${BASE_URL}/${ARCHIVE}" -o "${TMP_DIR}/${ARCHIVE}"

if curl -fsSL "${BASE_URL}/SHA256SUMS.txt" -o "${TMP_DIR}/SHA256SUMS.txt" 2>/dev/null; then
    EXPECTED="$(grep "  ${ARCHIVE}\$" "${TMP_DIR}/SHA256SUMS.txt" | awk '{print $1}' | head -n 1 || true)"
    if [ -n "${EXPECTED}" ]; then
        if command -v sha256sum >/dev/null 2>&1; then
            ACTUAL="$(sha256sum "${TMP_DIR}/${ARCHIVE}" | awk '{print $1}')"
        elif command -v shasum >/dev/null 2>&1; then
            ACTUAL="$(shasum -a 256 "${TMP_DIR}/${ARCHIVE}" | awk '{print $1}')"
        else
            ACTUAL=""
        fi
        if [ -n "${ACTUAL}" ] && [ "${ACTUAL}" != "${EXPECTED}" ]; then
            echo "dew install: SHA-256 mismatch for ${ARCHIVE} (expected ${EXPECTED}, got ${ACTUAL})" >&2
            exit 1
        fi
        echo "Verified SHA-256: ${EXPECTED}"
    fi
fi

mkdir -p "${INSTALL_DIR}"
tar -xzf "${TMP_DIR}/${ARCHIVE}" -C "${TMP_DIR}"

for bin in dew dew-ts dew-vm; do
    if [ -f "${TMP_DIR}/${bin}" ]; then
        cp "${TMP_DIR}/${bin}" "${INSTALL_DIR}/${bin}"
        chmod +x "${INSTALL_DIR}/${bin}"
    fi
done

echo ""
echo "Installed dew ${VERSION} -> ${INSTALL_DIR}"
case ":${PATH}:" in
    *":${INSTALL_DIR}:"*)
        ;;
    *)
        echo "Add to PATH: export PATH=\"${INSTALL_DIR}:\$PATH\""
        ;;
esac
echo ""
echo "Quickstart:"
echo "  dew init opencode        # OpenCode plugin + MCP server"
echo "  dew init claude          # Claude Code .mcp.json"
echo "  dew brief \"your goal\"    # Turn-1 SIMD + MaxSim orientation"
echo "  dew surprise             # Concept-surprise diff review"
echo "  dew check                # Architecture rules & symbol locks"
