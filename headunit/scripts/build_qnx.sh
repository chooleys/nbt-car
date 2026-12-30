#!/usr/bin/env bash
# Cross-compile universal ID6 NBT-CarLink (nbt-carlinkd + libNbtCarlink.so) for QNX 6.5.0 armv7
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${CARLINK_BUILD_DIR:-/tmp/nbt-carlink-build-qnx}"
DIST_DIR="${CARLINK_DIST_DIR:-/tmp/nbt-carlink-dist-qnx}"

if [[ -f /etc/profile.d/qnx650.sh ]]; then
  # shellcheck source=/dev/null
  source /etc/profile.d/qnx650.sh
fi

if [[ -z "${QNX_HOST:-}" || -z "${QNX_TARGET:-}" ]]; then
  echo "[ERROR] QNX_HOST and QNX_TARGET must be set."
  exit 1
fi

TOOLCHAIN_FILE="${ROOT_DIR}/cmake/qnx-armv7-toolchain.cmake"
if [[ -f /opt/qnx-cross/qnx-armv7.cmake ]]; then
  TOOLCHAIN_FILE="/opt/qnx-cross/qnx-armv7.cmake"
fi

MBED_PREFIX="${QNX_TARGET}/armle-v7/usr/local"
ENABLE_MMR="${CARLINK_USE_MMR:-ON}"
ENABLE_SCREEN="${CARLINK_ENABLE_SCREEN:-OFF}"
ENABLE_FFMPEG="${CARLINK_USE_FFMPEG:-OFF}"
if [[ -n "${CARLINK_USE_MBEDTLS:-}" ]]; then
  ENABLE_MBEDTLS="${CARLINK_USE_MBEDTLS}"
elif [[ -f "${MBED_PREFIX}/lib/libmbedcrypto.a" ]]; then
  ENABLE_MBEDTLS="ON"
else
  ENABLE_MBEDTLS="OFF"
fi

echo "[BUILD] QNX 6.5.0 armle-v7 universal ID6 (TOOLCHAIN=${TOOLCHAIN_FILE}, MMR=${ENABLE_MMR}, SCREEN=${ENABLE_SCREEN}, MBEDTLS=${ENABLE_MBEDTLS})"

rm -rf "${BUILD_DIR}"
cmake -G Ninja -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
  -DCMAKE_TOOLCHAIN_FILE="${TOOLCHAIN_FILE}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCARLINK_TARGET_QNX=ON \
  -DCARLINK_USE_MMR="${ENABLE_MMR}" \
  -DCARLINK_ENABLE_SCREEN="${ENABLE_SCREEN}" \
  -DCARLINK_USE_MBEDTLS="${ENABLE_MBEDTLS}" \
  -DMBEDTLS_PREFIX="${MBED_PREFIX}" \
  -DCARLINK_USE_FFMPEG="${ENABLE_FFMPEG}"

cmake --build "${BUILD_DIR}" -j"$(nproc 2>/dev/null || echo 4)"

rm -rf "${DIST_DIR}"
mkdir -p "${DIST_DIR}/opt/carlink" \
         "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink" \
         "${DIST_DIR}/var/opt/carlink"

cp "${BUILD_DIR}/nbt-carlinkd" "${DIST_DIR}/opt/carlink/nbt-carlinkd"
tr -d '\r' < "${ROOT_DIR}/scripts/pf_carlink" > "${DIST_DIR}/opt/carlink/pf_carlink"
cp "${BUILD_DIR}/libNbtCarlink.so" "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so"
cp "${ROOT_DIR}/hmi_assets/NbtCarlink.xml" "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/"
cp "${ROOT_DIR}/hmi_assets/NbtCarlink.manifest" "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/"
cp "${ROOT_DIR}/hmi_assets/NbtCarlink_ALL_Texts.zip" "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/"
cp "${ROOT_DIR}/hmi_assets/NbtCarlink_ALL_Images.zip" "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/"
tr -d '\r' < "${ROOT_DIR}/config/carlink.ini" > "${DIST_DIR}/var/opt/carlink/carlink.ini"
chmod 0755 "${DIST_DIR}/opt/carlink/nbt-carlinkd" "${DIST_DIR}/opt/carlink/pf_carlink"
chmod 0644 "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/"*

STRIP_BIN="${QNX_HOST}/usr/bin/arm-unknown-nto-qnx6.5.0eabi-strip"
READELF_BIN="${QNX_HOST}/usr/bin/arm-unknown-nto-qnx6.5.0eabi-readelf"
NM_BIN="${QNX_HOST}/usr/bin/arm-unknown-nto-qnx6.5.0eabi-nm"

"${STRIP_BIN}" --strip-unneeded "${DIST_DIR}/opt/carlink/nbt-carlinkd"
"${STRIP_BIN}" --strip-unneeded "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so"

echo "=== VERIFY nbt-carlinkd ==="
file "${DIST_DIR}/opt/carlink/nbt-carlinkd"
"${READELF_BIN}" -d "${DIST_DIR}/opt/carlink/nbt-carlinkd" | grep NEEDED || true
ls -lh "${DIST_DIR}/opt/carlink/nbt-carlinkd"

echo "=== VERIFY libNbtCarlink.so ==="
file "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so"
"${READELF_BIN}" -d "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so" | grep NEEDED || true
if "${READELF_BIN}" -d "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so" | grep NEEDED | grep -E 'libstdc\+\+|libcpp'; then
  echo "[FATAL] Forbidden C++ runtime DT_NEEDED detected in libNbtCarlink.so! Aborting build!"
  exit 1
fi
"${NM_BIN}" -S -D --defined-only "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so" | grep '00000018 D pluginAppInfo'
if "${NM_BIN}" -D -u "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so" | grep -E '_Unwind_|__aeabi_unwind|_Z'; then
  echo "[FATAL] Forbidden C++ unwind / STL undefined symbols detected in libNbtCarlink.so! Aborting build!"
  exit 1
fi
echo "[SAFETY GATE PASSED] Pure-C ABI + 24-byte pluginAppInfo + zero C++ runtime/unwind symbols in libNbtCarlink.so!"
ls -lh "${DIST_DIR}/opt/hmi/ID5/data/ro/Plugins/NbtCarlink/libNbtCarlink.so"

tar -czf "${ROOT_DIR}/nbt-carlink-qnx-armv7.tar.gz" -C "${DIST_DIR}" .
echo "[DONE] Universal ID6 bundle ready: ${ROOT_DIR}/nbt-carlink-qnx-armv7.tar.gz"
ls -lh "${ROOT_DIR}/nbt-carlink-qnx-armv7.tar.gz"

# Auto-sync compiled QNX bundle directly into Expo APK assets (.tgz avoids Android AAPT2 .gz stripping!)
APK_ASSETS_DIR="${ROOT_DIR}/../mobile-installer/modules/enet-ssh/android/src/main/assets"
mkdir -p "${APK_ASSETS_DIR}"
cp "${ROOT_DIR}/nbt-carlink-qnx-armv7.tar.gz" "${APK_ASSETS_DIR}/nbt-carlink-qnx-armv7.tgz"

# Sign official bundle with local-only ECDSA P-256 private key (key NEVER enters Git!)
SIGN_KEY="${CARLINK_SIGNING_KEY:-/mnt/c/Users/ZL/.nbt-carlink-signing/release-signing-key.pem}"
PUB_KEY="${ROOT_DIR}/../signing/official-public.pem"
SIG_FILE="${ROOT_DIR}/nbt-carlink-qnx-armv7.tar.gz.sig"
SIGNED_FLAG="false"
if [[ -s "${SIGN_KEY}" ]]; then
  openssl dgst -sha256 -sign "${SIGN_KEY}" "${ROOT_DIR}/nbt-carlink-qnx-armv7.tar.gz" | base64 -w 0 > "${SIG_FILE}"
  if [[ -s "${PUB_KEY}" ]]; then
    base64 -d "${SIG_FILE}" > /tmp/nbt_verify.sig
    openssl dgst -sha256 -verify "${PUB_KEY}" -signature /tmp/nbt_verify.sig "${ROOT_DIR}/nbt-carlink-qnx-armv7.tar.gz"
    rm -f /tmp/nbt_verify.sig
  fi
  cp "${SIG_FILE}" "${APK_ASSETS_DIR}/nbt-carlink-qnx-armv7.tgz.sig"
  SIGNED_FLAG="true"
  echo "[SIGN] ECDSA P-256 signature verified & synced to ${APK_ASSETS_DIR}/nbt-carlink-qnx-armv7.tgz.sig"
else
  rm -f "${SIG_FILE}" "${APK_ASSETS_DIR}/nbt-carlink-qnx-armv7.tgz.sig"
  echo "[WARN] Signing private key not found at ${SIGN_KEY}; bundle left unsigned."
fi

cat > "${APK_ASSETS_DIR}/bundle-meta.json" <<EOF
{
  "version": "1.3.3-id6-universal",
  "target": "qnx650-armv7le-hu-omap",
  "compiled": true,
  "signed": ${SIGNED_FLAG},
  "license": "GPL-3.0-only",
  "mbedtls": "${ENABLE_MBEDTLS}",
  "mmr": "${ENABLE_MMR}"
}
EOF
echo "[SYNC] Embedded compiled offline bundle into ${APK_ASSETS_DIR}"
