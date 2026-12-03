#!/usr/bin/env bash
# Checks the message of a C++ exception when the image has hidden copies of the standard type info.
#
# A static library built with -fno-rtti (the rocksdb archive of Crux) has weak hidden copies of the type info of
# std::exception, std::bad_alloc, std::logic_error and some other types. The image binds its references to these
# copies. On Apple arm64, libc++abi then finds that the type info of an exception from the C++ runtime library is
# not equal to the copy, so catch (const std::exception&) in the image misses that exception.
#
# The script generates the Swift/C++ glue of ci/hidden-rtti/hidden_rtti.djinni and links one program with the glue,
# the support library and the hidden copies. On the iOS simulator the copies come from build_version.o of the real
# rocksdb archive. On macOS, and when that archive is not available, they come from a C++ file built with -fno-rtti.
# The script checks with nm -m that std::exception, std::bad_alloc and std::logic_error are private definitions of
# the program. Then the program calls the glue and compares the message of each error value. The script runs on a Mac.
# If the script boots the simulator device, it shuts the device down at the end.
#
# Environment:
#   HEAD_JAR           prebuilt //src:djinni_deploy.jar, skips the Bazel build
#   BAZEL, BAZEL_ARGS  as in check-byte-identity.sh
#   SUPPORT_LIB        the support-lib to build with (default: support-lib of this tree)
#   MITTI_MOBILE_ROOT  mitti-mobile checkout with the staged crux-lib-deps (for the rocksdb archive)
#   ROCKSDB_ARCHIVE    the iOS simulator librocksdb.a (default: from MITTI_MOBILE_ROOT)
#   PLATFORMS          the platforms to run (default: "macos simulator")
#   SIM_DEVICE         the name of the simulator device (default: iPhone 17e)
#   KEEP_OUT           set to 1 to keep the work directory
set -euo pipefail

repo_root="$(cd "$(dirname "$0")/.." && pwd -P)"
src="$repo_root/ci/hidden-rtti"
support="${SUPPORT_LIB:-$repo_root/support-lib}"
platforms="${PLATFORMS:-macos simulator}"
device_name="${SIM_DEVICE:-iPhone 17e}"
archive="${ROCKSDB_ARCHIVE:-${MITTI_MOBILE_ROOT:+$MITTI_MOBILE_ROOT/crux/deps/crux-lib-deps/ios/Release/librocksdb.xcframework/ios-arm64-simulator/librocksdb.a}}"
absolute() { # <path> that exists; prints it as an absolute path
  printf '%s/%s\n' "$(cd "$(dirname "$1")" && pwd -P)" "$(basename "$1")"
}
if [ -f "$archive" ]; then archive="$(absolute "$archive")"; fi
work="$(mktemp -d "${TMPDIR:-/tmp}/djinni-hidden-rtti.XXXXXX")"
booted=""
cleanup() {
  if [ -n "$booted" ]; then xcrun simctl shutdown "$booted" >/dev/null 2>&1 || true; fi
  if [ "${KEEP_OUT:-0}" = 1 ]; then echo "kept: $work"; else rm -rf "$work"; fi
}
trap cleanup EXIT

if [ -n "${HEAD_JAR:-}" ]; then
  jar="$(absolute "$HEAD_JAR")"
else
  # shellcheck disable=SC2086
  (cd "$repo_root" && "${BAZEL:-bazel}" build ${BAZEL_ARGS:-} //src:djinni_deploy.jar >&2)
  jar="$repo_root/bazel-bin/src/djinni_deploy.jar"
fi

out="$work/out"
(cd "$src" && java -jar "$jar" \
  --cpp-out "$out/cpp" --cpp-namespace hr \
  --swift-out "$out/swift" --swift-module HiddenRtti \
  --swiftxx-out "$out/swiftxx" --swiftxx-include-cpp-prefix "../cpp/" \
  --idl hidden_rtti.djinni >/dev/null)

# The program must hold each type info as a private definition, as the Crux image does.
check_hidden_copies() { # <program>
  local program=$1 symbol lines status=0
  for symbol in __ZTISt9exception __ZTISt9bad_alloc __ZTISt11logic_error; do
    lines="$(nm -m "$program" | grep -E " ${symbol}\$" || true)"
    echo "nm -m: ${lines:-<no symbol $symbol>}"
    if ! grep -q "non-external" <<<"$lines" || grep -v -e "non-external" -e "undefined" <<<"$lines" | grep -q .; then
      echo "FAIL: $symbol is not a private definition of the program" >&2
      status=1
    fi
  done
  return "$status"
}

build_program() { # <platform> <program>
  local platform=$1 program=$2 objs="$work/objs-$1" f copies
  local -a cxx
  if [ "$platform" = simulator ]; then
    cxx=(xcrun -sdk iphonesimulator clang++ -target arm64-apple-ios17.0-simulator)
  else
    cxx=(xcrun -sdk macosx clang++)
  fi
  mkdir -p "$objs"
  local -a flags=(-std=c++20 -O2 -Wno-deprecated-declarations -DDATAREF_OBJC=1
    -I "$out" -I "$out/cpp" -I "$support/cpp" -I "$support/swiftxx" -I "$support")
  for f in "$support"/swiftxx/*.cpp "$support/objc/DataRef_objc.cpp" "$out"/swiftxx/*.cpp "$src/thrower_impl.cpp" "$src/main.cpp"; do
    "${cxx[@]}" "${flags[@]}" -c "$f" -o "$objs/$(basename "$f").o"
  done
  if [ "$platform" = simulator ] && [ -f "$archive" ]; then
    # build_version.o has the hidden copies and needs no other member of the archive.
    (cd "$objs" && ar x "$archive" build_version.o)
    copies="build_version.o of $archive"
  else
    "${cxx[@]}" -std=c++20 -O2 -fno-rtti -c "$src/no_rtti_copies.cpp" -o "$objs/build_version.o"
    copies="ci/hidden-rtti/no_rtti_copies.cpp built with -fno-rtti"
  fi
  "${cxx[@]}" "$objs"/*.o -framework CoreFoundation -o "$program"
  echo "hidden copies: $copies"
}

pick_device() {
  xcrun simctl list devices available -j | python3 -c '
import json, sys
name = sys.argv[1]
devices = [d for runtime in json.load(sys.stdin)["devices"].values() for d in runtime if d["name"] == name]
booted = [d for d in devices if d["state"] == "Booted"]
chosen = (booted or devices)
print((chosen[0]["udid"] + " " + chosen[0]["state"]) if chosen else "")
' "$device_name"
}

status=0
for platform in $platforms; do
  echo "== $platform"
  program="$work/hidden-rtti-$platform"
  build_program "$platform" "$program"
  check_hidden_copies "$program" || status=1
  if [ "$platform" = simulator ]; then
    read -r udid state <<<"$(pick_device)"
    [ -n "${udid:-}" ] || { echo "FAIL: no simulator device named $device_name" >&2; exit 1; }
    if [ "$state" != Booted ]; then
      xcrun simctl boot "$udid"
      booted="$udid"
    fi
    echo "simulator: $device_name ($udid)"
    xcrun simctl spawn "$udid" "$program" || status=1
  else
    "$program" || status=1
  fi
done

# getError must give a short message, not stop the program, when the copy of a long message cannot allocate.
echo "== error copy (macos)"
copy_objs="$work/objs-error-copy"
mkdir -p "$copy_objs"
for f in "$support"/swiftxx/*.cpp "$support/objc/DataRef_objc.cpp" "$src/error_copy.cpp"; do
  xcrun -sdk macosx clang++ -std=c++20 -O2 -Wno-deprecated-declarations -DDATAREF_OBJC=1 \
    -I "$support/cpp" -I "$support/swiftxx" -I "$support" -c "$f" -o "$copy_objs/$(basename "$f").o"
done
xcrun -sdk macosx clang++ "$copy_objs"/*.o -framework CoreFoundation -o "$work/error-copy"
"$work/error-copy" || status=1
exit "$status"
