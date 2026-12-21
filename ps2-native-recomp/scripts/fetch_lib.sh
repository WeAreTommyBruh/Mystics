# Shared by fetch_sdl2.sh, fetch_wgpu.sh and fetch_dxc.sh (sourced; the caller sets $here to the repo root).
# Two things on top of a plain curl call (docs/fetch-retry.md):
#  1. A download is tried again several times with a pause, because GitHub's release servers time out now and then
#     (HTTP 504) for some players.
#  2. A file that the player saved by hand into <repo>/downloads/ (under the exact name from the URL) is used instead of
#     downloading, when its SHA-256 is the expected one.

# SHA-256 of a file: sha256sum on Linux, Git Bash and BusyBox, shasum on macOS, Python as the last resort.
# The hash runs inside the file's folder with the plain file name: Git Bash does not turn a path that holds an apostrophe
# ("D:/Sam's Games/...") into a Windows path for a program that is not a bash one, so BusyBox's sha256sum could not open it
# (a player's build stopped at "wrong SHA-256").
fetch_sha256() {
  fs_dir=$(dirname "$1"); fs_name=$(basename "$1")
  if command -v sha256sum > /dev/null; then (cd "$fs_dir" && sha256sum "$fs_name") | cut -d' ' -f1
  elif command -v shasum > /dev/null; then (cd "$fs_dir" && shasum -a 256 "$fs_name") | cut -d' ' -f1
  else (cd "$fs_dir" && python -I -c "import hashlib,sys;print(hashlib.sha256(open(sys.argv[1],'rb').read()).hexdigest())" "$fs_name"); fi
}

# fetch_download <label> <folder> <file name to write there> <url> <expected sha256>
# Returns 0 when <folder>/<file name> exists afterwards, 1 (after a message that says what to do by hand) when not.
# curl runs inside <folder> with a plain file name: curl from Git for Windows reads its command line in the ANSI code page
# and cannot open a folder with letters outside it (fetch_wgpu.sh).
fetch_download() {
  fd_label=$1; fd_dir=$2; fd_out=$3; fd_url=$4; fd_sha=$5
  fd_name=${fd_url##*/}
  fd_hand="$here/downloads/$fd_name"
  if [ -f "$fd_hand" ]; then
    if [ "$(fetch_sha256 "$fd_hand")" = "$fd_sha" ] && cp "$fd_hand" "$fd_dir/$fd_out"; then
      echo "$fd_label: using the file you saved by hand: $fd_hand"
      return 0
    fi
    echo "$fd_label: ignoring $fd_hand (it is not the expected file); downloading instead" >&2
  fi
  # --retry-all-errors needs curl 7.71 (2020); an older curl (Windows 10's own) still retries timeouts and HTTP 5xx with --retry.
  fd_flags="--retry 5 --retry-delay 5 --connect-timeout 30 --speed-limit 1000 --speed-time 60"
  if { curl --help all 2> /dev/null || curl --help 2> /dev/null; } | grep -q -e '--retry-all-errors'; then
    fd_flags="$fd_flags --retry-all-errors"
  fi
  # shellcheck disable=SC2086
  if (cd "$fd_dir" && curl -fL $fd_flags -o "$fd_out" "$fd_url"); then return 0; fi
  rm -f "$fd_dir/$fd_out"
  fd_show="$here/downloads"
  if command -v cygpath > /dev/null; then fd_show=$(cygpath -w "$fd_show"); fi
  echo "$fd_label: download failed: $fd_url" >&2
  echo "  To get it by hand: open that link in a browser, save the file as $fd_name, put it into $fd_show, then run this again (in the app: press Try again)." >&2
  return 1
}

# fetch_unzip <folder> <zip file name in it> [<subfolder of <folder> to unpack into>]
# Unpacks a zip with whatever can read one. Git Bash's own tar is GNU tar, which cannot ("This does not look like a tar
# archive"), and it comes before Windows' tar.exe (bsdtar, Windows 10 1803+) on Git Bash's PATH, so Windows' tar.exe is
# called by its full path. The tool runs inside the folder with a plain file name: curl from Git for Windows and tar.exe read
# their command line in the ANSI code page and cannot open a folder with letters outside it (Chinese on a Western Windows).
fetch_unzip() {
  fu_dir=$1; fu_zip=$2; fu_into=${3:-.}
  mkdir -p "$fu_dir/$fu_into"
  if command -v unzip > /dev/null; then (cd "$fu_dir/$fu_into" && unzip -o -q "$(fetch_rel "$fu_into")$fu_zip") && return 0; fi
  if [ -n "${SYSTEMROOT:-}" ] && command -v cygpath > /dev/null; then
    fu_wtar="$(cygpath -u "$SYSTEMROOT")/System32/tar.exe"
    if [ -f "$fu_wtar" ]; then (cd "$fu_dir/$fu_into" && "$fu_wtar" -xf "$(fetch_rel "$fu_into")$fu_zip") && return 0; fi
  fi
  if tar --version 2> /dev/null | grep -q bsdtar; then (cd "$fu_dir/$fu_into" && tar -xf "$(fetch_rel "$fu_into")$fu_zip") && return 0; fi
  for fu_7z in 7z "${ProgramW6432:-/nonexistent}/7-Zip/7z.exe" "${ProgramFiles:-/nonexistent}/7-Zip/7z.exe"; do
    if command -v "$fu_7z" > /dev/null 2>&1 || [ -f "$fu_7z" ]; then
      (cd "$fu_dir/$fu_into" && "$fu_7z" x -y -bd "$(fetch_rel "$fu_into")$fu_zip" > /dev/null) && return 0
    fi
  done
  for fu_py in python3 python py; do
    if "$fu_py" -c 'import sys; sys.exit(sys.version_info < (3,))' > /dev/null 2>&1; then
      (cd "$fu_dir/$fu_into" && "$fu_py" -I -m zipfile -e "$(fetch_rel "$fu_into")$fu_zip" .) && return 0
    fi
  done
  echo "could not unpack $fu_dir/$fu_zip: no unzip, Windows tar.exe, 7-Zip or Python found" >&2
  return 1
}
# "../" for each level of a relative subfolder ("." gives nothing), so the zip is named from inside it
fetch_rel() {
  case "$1" in .|"") return 0 ;; esac
  printf '%s' "$1" | sed 's#[^/][^/]*#..#g; s#$#/#'
}
