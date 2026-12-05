#!/usr/bin/env bash
# Builds a RackBridge release: Release-configuration builds of RackBridge and RackBridge Input (VST3 and AUv2),
# signed with the Developer ID Application identity in the login keychain (hardened runtime, secure timestamp),
# notarized and stapled when a notarytool keychain profile exists, then ONE zip, RackBridge-<version>-macOS.zip (a
# folder RackBridge-<version>/ with the four bundles and an Install.txt), and SHA256SUMS in releases/v<version>/
# (git-ignored). The zip is unzipped again and every bundle in it re-verified. Uploads nothing: it prints the `gh release create` command instead.
#
#   scripts/release.sh <version>      e.g. scripts/release.sh 0.3.0
#
# Refuses to run on a dirty tree, when <version> differs from PLUG_VERSION_STR in RackBridge/config.h or
# RackBridgeInput/config.h, or when releases/v<version>/ already exists.
#
# The builds never touch ~/Library/Audio/Plug-Ins: the projects install their products through
# DEPLOYMENT_LOCATION=YES with DSTROOT=$(VST3_PATH) / $(AU_PATH) (iPlug2's common-mac.xcconfig points those at
# ~/Library/Audio/Plug-Ins), so DSTROOT, VST3_PATH and AU_PATH are redirected into build/release-<version>/, and
# SCRIPTS_PATH points at a no-op clear_audiounit_caches.command so the AU build neither deletes the AU caches nor
# kills AudioComponentRegistrar. The installed RackBridge bundles are fingerprinted before and after; any change fails.
#
# Environment:
#   RACKBRIDGE_NOTARY_PROFILE   notarytool keychain profile (default: rackbridge-notary). Created once by the owner
#                               with `xcrun notarytool store-credentials rackbridge-notary ...` (docs/development.md).
#   RACKBRIDGE_SIGN_IDENTITY    SHA-1 of the signing identity, only needed when the keychain holds more than one
#                               "Developer ID Application" identity.
#
# Exit status: 0 signed, notarized and stapled; 3 signed but not notarized (no keychain profile): the zip exists but
# is not for upload; 1 any failure; 2 usage or a refused precondition.

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ROOT"

die() { echo "release.sh: $*" >&2; exit 1; }
refuse() { echo "release.sh: $*" >&2; exit 2; }
say() { echo; echo "=== $* ==="; }

[ $# -eq 1 ] || refuse "usage: scripts/release.sh <version>   (e.g. 0.3.0)"
VERSION="$1"
[[ "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || refuse "version '$VERSION' is not of the form X.Y.Z"

NOTARY_PROFILE="${RACKBRIDGE_NOTARY_PROFILE:-rackbridge-notary}"
EXPECTED_IPLUG2=61c042e93
IPLUG2="$ROOT/../iPlug2"
OUT="$ROOT/releases/v$VERSION"
BUILD="$ROOT/build/release-$VERSION"
DST="$BUILD/dst"
BUNDLES=(RackBridge.vst3 RackBridge.component RackBridgeInput.vst3 RackBridgeInput.component)

# --- preconditions ----------------------------------------------------------------------------------------------

say "Preconditions"
if [ -n "$(git status --porcelain)" ]; then
    git status --short >&2
    refuse "the working tree is not clean; commit or remove the changes above first"
fi
COMMIT="$(git rev-parse --short HEAD)"
echo "commit $COMMIT, clean tree"

for cfg in RackBridge/config.h RackBridgeInput/config.h; do
    v="$(sed -nE 's/^#define[[:space:]]+PLUG_VERSION_STR[[:space:]]+"([^"]*)".*/\1/p' "$cfg")"
    [ "$v" = "$VERSION" ] || refuse "$cfg has PLUG_VERSION_STR \"$v\", not \"$VERSION\""
done
echo "PLUG_VERSION_STR is $VERSION in both config.h files"

if tag_commit="$(git rev-parse -q --verify "refs/tags/v$VERSION^{commit}" 2>/dev/null)"; then
    if [ "$tag_commit" = "$(git rev-parse HEAD)" ]; then
        echo "tag v$VERSION points at HEAD"
    else
        echo "warning: tag v$VERSION exists but points at $(git rev-parse --short "$tag_commit"), not HEAD"
    fi
else
    echo "warning: no tag v$VERSION yet; create and push it before uploading"
fi

[ -e "$OUT" ] && refuse "$OUT already exists; remove it to rebuild this version"

[ -d "$IPLUG2/Dependencies/IPlug/VST3_SDK/pluginterfaces" ] \
    || refuse "no iPlug2 with its VST3 SDK at $IPLUG2 (see docs/development.md, Build)"
iplug2_head="$(git -C "$IPLUG2" rev-parse --short=9 HEAD 2>/dev/null || echo unknown)"
if [ "$iplug2_head" = "$EXPECTED_IPLUG2" ]; then
    echo "iPlug2 at $iplug2_head"
else
    echo "warning: iPlug2 at $iplug2_head, releases so far were built at $EXPECTED_IPLUG2"
fi

# The signing identity: matched by its kind, used by its SHA-1 only; its name is never printed or stored.
identities="$(security find-identity -v -p codesigning | awk '/"Developer ID Application: / { print $2 }' | sort -u)"
if [ -n "${RACKBRIDGE_SIGN_IDENTITY:-}" ]; then
    grep -qx "$RACKBRIDGE_SIGN_IDENTITY" <<<"$identities" \
        || refuse "RACKBRIDGE_SIGN_IDENTITY is not a valid Developer ID Application identity in the keychain"
    SIGN_ID="$RACKBRIDGE_SIGN_IDENTITY"
else
    count="$(grep -c . <<<"$identities" || true)"
    [ "$count" -ge 1 ] || refuse "no valid \"Developer ID Application\" identity in the keychain"
    [ "$count" -eq 1 ] || refuse "$count Developer ID Application identities; set RACKBRIDGE_SIGN_IDENTITY to the SHA-1 of one (security find-identity -v -p codesigning)"
    SIGN_ID="$identities"
fi
echo "signing identity: one Developer ID Application identity found (name not shown)"

# --- fingerprint of the installed plug-ins ------------------------------------------------------------------------

PLUGINS="$HOME/Library/Audio/Plug-Ins"
fingerprint() {
    local b
    for b in "$PLUGINS"/VST3/RackBridge*.vst3 "$PLUGINS"/Components/RackBridge*.component; do
        [ -e "$b" ] || continue
        find "$b" -exec stat -f '%m %z %N' {} +
    done | LC_ALL=C sort -k3
}
rm -rf "$BUILD"
mkdir -p "$BUILD"
fingerprint >"$BUILD/installed-before.txt"
echo "installed RackBridge bundles: $(grep -c . "$BUILD/installed-before.txt" || true) files fingerprinted"

check_installed_untouched() {
    fingerprint >"$BUILD/installed-after.txt"
    if ! cmp -s "$BUILD/installed-before.txt" "$BUILD/installed-after.txt"; then
        diff "$BUILD/installed-before.txt" "$BUILD/installed-after.txt" >&2 || true
        die "the installed plug-ins in $PLUGINS changed during the release build"
    fi
}

# --- build ---------------------------------------------------------------------------------------------------------

mkdir -p "$BUILD/noop-scripts" "$DST"
printf '#!/bin/sh\necho "release.sh: AU caches left alone"\n' >"$BUILD/noop-scripts/clear_audiounit_caches.command"
chmod +x "$BUILD/noop-scripts/clear_audiounit_caches.command"

build_scheme() {  # project scheme
    local project="$1" scheme="$2"
    local log="$BUILD/$(basename "$project" -macOS.xcodeproj)-$scheme.log"
    echo "+ xcodebuild -project $project -scheme $scheme -configuration Release (log: ${log#$ROOT/})"
    if ! xcodebuild -project "$project" -scheme "$scheme" -configuration Release \
        -derivedDataPath "$BUILD/DerivedData" \
        SYMROOT="$BUILD/sym" OBJROOT="$BUILD/obj" \
        DSTROOT="$DST" VST3_PATH="$DST" AU_PATH="$DST" SCRIPTS_PATH="$BUILD/noop-scripts" \
        CODE_SIGN_STYLE=Manual CODE_SIGN_IDENTITY=- DEVELOPMENT_TEAM= PROVISIONING_PROFILE_SPECIFIER= \
        CODE_SIGN_ENTITLEMENTS= build >"$log" 2>&1; then
        tail -n 30 "$log" >&2
        die "xcodebuild $scheme failed for $project (see $log)"
    fi
    grep -q "BUILD SUCCEEDED" "$log" || die "BUILD SUCCEEDED missing in $log"
}

say "Build (Release)"
build_scheme RackBridge/projects/RackBridge-macOS.xcodeproj macOS-VST3
build_scheme RackBridge/projects/RackBridge-macOS.xcodeproj macOS-AUv2
build_scheme RackBridgeInput/projects/RackBridgeInput-macOS.xcodeproj macOS-VST3
build_scheme RackBridgeInput/projects/RackBridgeInput-macOS.xcodeproj macOS-AUv2
check_installed_untouched
echo "installed plug-ins untouched"

home_paths() {  # file or folder: how many times this Mac's home path occurs in its bytes
    { LC_ALL=C grep -r -a -o -F "$HOME/" "$1" || true; } | wc -l | tr -d ' '
}

# The linker leaves a debug map in each executable: the source and object file paths of the build, under this
# Mac's home folder. dsymutil has already read it into the dSYMs (kept in releases/v<version>/local/), so it is
# stripped (strip -S: debug entries only; exported and local symbols and the UUID stay, so the dSYMs still match).
for b in "${BUNDLES[@]}"; do
    [ -d "$DST/$b" ] || die "the build did not produce $b in $DST"
    exe="$DST/$b/Contents/MacOS/$(defaults read "$DST/$b/Contents/Info" CFBundleExecutable)"
    [ -f "$exe" ] || die "no executable in $b"
    v="$(defaults read "$DST/$b/Contents/Info" CFBundleShortVersionString)"
    [ "$v" = "$VERSION" ] || die "$b has CFBundleShortVersionString $v, not $VERSION"
    before="$(home_paths "$exe")"
    strip_out="$(strip -S "$exe" 2>&1)" || die "strip -S failed for $b: $strip_out"
    [ -z "$strip_out" ] || grep -v 'will invalidate the code signature' <<<"$strip_out" || true
    left="$(home_paths "$DST/$b")"
    [ "$left" -eq 0 ] || die "$b still holds this Mac's home path $left times after strip -S"
    echo "$b: $(lipo -archs "$exe"), version $v, debug map stripped ($before home paths before, 0 now)"
done

# --- sign ----------------------------------------------------------------------------------------------------------

sign() { codesign --force --timestamp --options runtime --sign "$SIGN_ID" "$1" 2>&1 | sed "s|$DST/||"; }

say "Sign (Developer ID, hardened runtime, secure timestamp)"
for b in "${BUNDLES[@]}"; do
    path="$DST/$b"
    xattr -cr "$path"
    # Inside out: nested code first, deepest first, then the bundle itself.
    nested="$(find "$path/Contents" -mindepth 1 \( -name '*.dylib' -o -name '*.framework' -o -name '*.bundle' \
        -o -name '*.appex' -o -name '*.app' -o -name '*.xpc' -o -name '*.so' \) -print \
        | awk '{ print gsub("/", "/") "\t" $0 }' | sort -rn | cut -f2-)"
    if [ -n "$nested" ]; then
        while IFS= read -r n; do
            echo "  nested: ${n#$DST/}"
            sign "$n"
        done <<<"$nested"
    fi
    sign "$path"
    codesign --verify --deep --strict --verbose=2 "$path" 2>&1 | sed "s|$DST/||"
    details="$(codesign -d --verbose=2 "$path" 2>&1)"
    grep -q 'flags=.*runtime' <<<"$details" || die "$b is not signed with the hardened runtime"
    grep -q '^Timestamp=' <<<"$details" || die "$b has no secure timestamp"
    echo "$b: hardened runtime, $(grep '^Timestamp=' <<<"$details")"
done

# Gatekeeper's verdict on a downloaded bundle (spctl's install assessment, the one that applies to plug-ins).
# The origin line names the certificate holder and is dropped.
gatekeeper() {  # bundle
    spctl --assess --type install -vv "$DST/$1" 2>&1 | grep -v '^origin=' | sed "s|$DST/||" || true
}

# --- notarize -----------------------------------------------------------------------------------------------------

zip_all() {  # notarized|unnotarized: what the bundles in the zip must pass when unzipped
    local mode="$1" b
    local name="RackBridge-$VERSION" zip="RackBridge-$VERSION-macOS.zip"
    local stage="$BUILD/package/$name"
    mkdir -p "$OUT"
    rm -rf "$BUILD/package"
    mkdir -p "$stage"
    for b in "${BUNDLES[@]}"; do ditto "$DST/$b" "$stage/$b"; done
    cat >"$stage/Install.txt" <<TXT
RackBridge $VERSION

Requires macOS 15 or later and Ableton Live 12.

Move the plug-ins into your home folder's Library:
  RackBridge.vst3 and RackBridgeInput.vst3            to  ~/Library/Audio/Plug-Ins/VST3
  RackBridge.component and RackBridgeInput.component  to  ~/Library/Audio/Plug-Ins/Components

One format is enough: VST3 or Audio Unit.
RackBridge is the instrument. RackBridge Input is the companion effect that reads the rack's inputs.

Then let Live rescan its plug-ins (Settings > Plug-Ins) and follow the getting-started guide:
docs/getting-started.md in the RackBridge repository.
TXT
    ditto -c -k --keepParent --norsrc --noextattr "$stage" "$OUT/$zip"
    # The zip as a downloader gets it: unzipped elsewhere, every bundle checked as before zipping.
    local check="$BUILD/unzipped"
    rm -rf "$check"
    mkdir -p "$check"
    ditto -x -k "$OUT/$zip" "$check"
    [ -f "$check/$name/Install.txt" ] || die "$zip has no $name/Install.txt"
    [ "$(home_paths "$check")" -eq 0 ] || die "$zip holds this Mac's home path"
    for b in "${BUNDLES[@]}"; do
        [ -d "$check/$name/$b" ] || die "$zip has no $name/$b"
        codesign --verify --deep --strict "$check/$name/$b" || die "$b's signature is broken in $zip"
        if [ "$mode" = notarized ]; then
            xcrun stapler validate "$check/$name/$b" >/dev/null || die "stapler validate failed for $b in $zip"
            spctl --assess --type install "$check/$name/$b" 2>/dev/null || die "Gatekeeper rejects $b in $zip"
        fi
        echo "$b: verified in $zip"
    done
    (cd "$OUT" && shasum -a 256 "$zip" >SHA256SUMS)
    local dsyms
    dsyms="$(find "$BUILD/sym" -name '*.dSYM' -maxdepth 3 -type d | sort -u)"
    if [ -n "$dsyms" ]; then   # kept for symbolicating crash reports; not part of the release
        mkdir -p "$BUILD/dSYMs" "$OUT/local"
        while IFS= read -r d; do ditto "$d" "$BUILD/dSYMs/$(basename "$d")"; done <<<"$dsyms"
        ditto -c -k --keepParent "$BUILD/dSYMs" "$OUT/local/RackBridge-$VERSION-dSYMs.zip"
    fi
    echo
    echo "releases/v$VERSION:"
    (cd "$OUT" && ls -l "$zip" SHA256SUMS && cat SHA256SUMS)
    if [ -d "$OUT/local" ]; then echo "(debug symbols, not for upload: releases/v$VERSION/local/)"; fi
}

say "Notarize"
profile_err="$(xcrun notarytool history --keychain-profile "$NOTARY_PROFILE" 2>&1 >/dev/null)" && have_profile=1 || have_profile=0
if [ "$have_profile" -eq 0 ]; then
    if grep -qi "no keychain password item found\|not found\|could not find" <<<"$profile_err"; then
        echo "No notarytool keychain profile \"$NOTARY_PROFILE\"."
    else
        echo "The notarytool keychain profile \"$NOTARY_PROFILE\" could not be used:"
        echo "$profile_err" | head -n 5
    fi
    for b in "${BUNDLES[@]}"; do gatekeeper "$b"; done
    zip_all unnotarized
    check_installed_untouched
    cat <<EOF

Stopped after signing: this zip is signed but NOT notarized, so macOS blocks it on other Macs after a
download. Do not upload it. To notarize, create the keychain profile once, yourself, in a terminal (it asks
for an app-specific password made at account.apple.com; an App Store Connect API key works too, see
docs/development.md, Releases):

    xcrun notarytool store-credentials $NOTARY_PROFILE --apple-id <apple-id> --team-id <team-id>

then remove releases/v$VERSION and run scripts/release.sh $VERSION again (or set RACKBRIDGE_NOTARY_PROFILE to an
existing profile's name).
EOF
    exit 3
fi

echo "keychain profile \"$NOTARY_PROFILE\" found"
# One submission for all four bundles: a zip of a folder holding them.
mkdir -p "$BUILD/notary/RackBridge-$VERSION"
for b in "${BUNDLES[@]}"; do ditto "$DST/$b" "$BUILD/notary/RackBridge-$VERSION/$b"; done
ditto -c -k --keepParent --norsrc --noextattr "$BUILD/notary/RackBridge-$VERSION" "$BUILD/notary/submission.zip"
echo "+ xcrun notarytool submit (4 bundles) --keychain-profile $NOTARY_PROFILE --wait"
set +e
xcrun notarytool submit "$BUILD/notary/submission.zip" --keychain-profile "$NOTARY_PROFILE" --wait --timeout 1h \
    --output-format json >"$BUILD/notary/submit.json" 2>"$BUILD/notary/submit.err"
rc=$?
set -e
sub_id="$(plutil -extract id raw -o - "$BUILD/notary/submit.json" 2>/dev/null || true)"
status="$(plutil -extract status raw -o - "$BUILD/notary/submit.json" 2>/dev/null || true)"
echo "submission ${sub_id:-?}: ${status:-no status} (notarytool exit $rc)"
if [ -n "$sub_id" ]; then
    xcrun notarytool log "$sub_id" --keychain-profile "$NOTARY_PROFILE" "$BUILD/notary/log.json" >/dev/null 2>&1 || true
fi
if [ "$status" != "Accepted" ]; then
    cat "$BUILD/notary/submit.err" >&2
    [ -f "$BUILD/notary/log.json" ] && echo "notary log: $BUILD/notary/log.json" >&2
    die "notarization did not succeed"
fi

say "Staple"
for b in "${BUNDLES[@]}"; do
    xcrun stapler staple "$DST/$b" >/dev/null || die "stapler could not staple $b"
    xcrun stapler validate "$DST/$b" >/dev/null || die "stapler validate failed for $b"
    codesign --verify --deep --strict "$DST/$b" || die "$b's signature is broken after stapling"
    echo "$b: ticket stapled"
    gatekeeper "$b"
    spctl --assess --type install "$DST/$b" 2>/dev/null || die "Gatekeeper rejects $b after notarization"
done

zip_all notarized
check_installed_untouched
echo "installed plug-ins untouched"

cat <<EOF

Release v$VERSION is ready (commit $COMMIT). Nothing was uploaded. To publish it as a draft on GitHub:

    gh release create v$VERSION --draft --verify-tag --title "RackBridge $VERSION" --generate-notes \\
      releases/v$VERSION/RackBridge-$VERSION-macOS.zip releases/v$VERSION/SHA256SUMS
EOF
