#!/usr/bin/env bash
# One-step installer for Twitch Viewer.
#
#   ./install.sh              install
#   ./install.sh --uninstall  remove everything this script installed
#   ./install.sh --dry-run    show what would happen without changing anything
#   ./install.sh --yes        don't ask for confirmation
set -uo pipefail

# ==== App configuration (the only part that normally changes per app) ======
APP=twitch-viewer                             # command name, package name, .desktop/.svg basename
APP_NAME="Twitch Viewer"
APP_DESC="Lightweight Twitch player with chat, 7TV/BTTV/FFZ emotes and ad blocking"
APP_KIND=binary                   # python: run as `python3 -m $PY_MODULE`; binary: copy $BINARY
PY_MODULE=""                 # python: package directory (needs __main__.py)
BINARY=build-pkg/twitch-viewer                       # binary: path of the built executable, relative to this script
DEPS_ARCH="glfw mpv curl libwebp openssl freetype2 fontconfig libglvnd"               # runtime packages per distro family
DEPS_DEBIAN=""
DEPS_FEDORA=""
DEPS_SUSE=""
UDEV_RULES=()             # e.g. (udev/70-myapp.rules); empty if no device access needed
INSTALL_SUMMARY=(                       # shown to the user before they confirm
  "the '$APP' command (built from this folder)"
  "an app-menu entry \"$APP_NAME\" with its icon"
  "your settings stay in ~/.config/twitch-viewer (not touched by install or uninstall)"
)

# Optional final check, shown as the last step. Print with ok/warn/info; never fail here.
post_install_check() {
  if ((DRY_RUN)); then info "(dry run: skipping the launch check)"; return; fi
  local bin
  bin=$(command -v "$APP") || { warn "'$APP' not on PATH yet; open a new terminal"; return; }
  ok "'$APP' is installed at $bin"
  local missing
  missing=$(ldd "$bin" 2>/dev/null | grep 'not found' || true)
  if [[ -z $missing ]]; then ok "all the libraries it needs are present"; else warn "missing libraries:"; info "$missing"; fi
  if [[ -f /usr/share/applications/$APP.desktop || -f $PREFIX/share/applications/$APP.desktop ]]; then
    ok "\"$APP_NAME\" is in your app menu (it may take a few seconds to appear)"
  else
    warn "app-menu entry not found; log out and back in if it doesn't show up"
  fi
  info "Start it from the app menu, or run: $APP [channel]"
}
# ===========================================================================

PREFIX=/usr/local                       # non-Arch installs
LIB_DIR=$PREFIX/lib/$APP
MANIFEST=$LIB_DIR/.installed-files
SRC=$(cd "$(dirname "$0")" && pwd)
LOG=$(mktemp -t "$APP-install.XXXXXX.log")

DRY_RUN=0 ASSUME_YES=0 MODE=install
for arg in "$@"; do
  case $arg in
    --uninstall) MODE=uninstall ;;
    --dry-run) DRY_RUN=1 ;;
    -y|--yes) ASSUME_YES=1 ;;
    -h|--help) sed -n '2,8p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option: $arg (try --help)"; exit 2 ;;
  esac
done

# --- output ---------------------------------------------------------------
if [[ -t 1 ]]; then
  B=$'\e[1m' DIM=$'\e[2m' RED=$'\e[31m' GRN=$'\e[32m' YEL=$'\e[33m' CYN=$'\e[36m' R=$'\e[0m'
else
  B='' DIM='' RED='' GRN='' YEL='' CYN='' R=''
fi
STEP=0 TOTAL=0

banner() {
  printf '\n%s  %s%s\n' "$B$CYN" "$1" "$R"
  printf '%s  %s%s\n\n' "$DIM" "$2" "$R"
}
step() { STEP=$((STEP + 1)); printf '\n%s[%d/%d] %s%s\n' "$B" "$STEP" "$TOTAL" "$1" "$R"; }
info() { printf '      %s\n' "$*"; }
ok()   { printf '      %s✔%s %s\n' "$GRN" "$R" "$*"; }
warn() { printf '      %s!%s %s\n' "$YEL" "$R" "$*"; }
fail() {
  printf '      %s✖ %s%s\n' "$RED" "$*" "$R"
  if [[ -s $LOG ]]; then
    printf '\n%sLast lines of the log (%s):%s\n' "$DIM" "$LOG" "$R"
    tail -n 15 "$LOG" | sed 's/^/      /'
  fi
  printf '\n%sInstallation stopped. Nothing after this step was changed.%s\n' "$RED" "$R"
  exit 1
}

# run "description" cmd...  : runs with a spinner, output goes to the log
run() {
  local msg=$1; shift
  if ((DRY_RUN)); then
    printf '      %s→%s %s %s(would run: %s)%s\n' "$CYN" "$R" "$msg" "$DIM" "$*" "$R"
    return 0
  fi
  echo "### $msg: $*" >>"$LOG"
  "$@" >>"$LOG" 2>&1 &
  local pid=$! frames='⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏' i=0
  if [[ -t 1 ]]; then
    while kill -0 "$pid" 2>/dev/null; do
      printf '\r      %s%s%s %s' "$CYN" "${frames:i++%${#frames}:1}" "$R" "$msg"
      sleep 0.1
    done
  fi
  local status=0
  wait "$pid" || status=$?
  [[ -t 1 ]] && printf '\r\e[K'
  ((status == 0)) && ok "$msg" || fail "Failed: $msg"
}

confirm() {
  ((ASSUME_YES || DRY_RUN)) && return 0
  read -r -p "      $1 [Y/n] " reply
  [[ -z $reply || $reply =~ ^[Yy] ]]
}

# --- system detection -----------------------------------------------------
detect_distro() {
  local id='' like=''
  if [[ -r /etc/os-release ]]; then
    id=$(. /etc/os-release; echo "${ID:-}")
    like=$(. /etc/os-release; echo "${ID_LIKE:-}")
    PRETTY=$(. /etc/os-release; echo "${PRETTY_NAME:-$id}")
  fi
  case " $id $like " in
    *" arch "*) FAMILY=arch ;;
    *" debian "*|*" ubuntu "*) FAMILY=debian ;;
    *" fedora "*|*" rhel "*) FAMILY=fedora ;;
    *" suse "*|*" opensuse "*) FAMILY=suse ;;
    *) FAMILY=unknown ;;
  esac
  # Testing hook: INSTALL_FAMILY=debian ./install.sh --dry-run previews another distro's path.
  FAMILY=${INSTALL_FAMILY:-$FAMILY}
}

sudo_keepalive() {
  ((DRY_RUN)) && return 0
  info "Some steps need administrator rights. You may be asked for your password once."
  sudo -v || fail "could not get administrator rights"
  ( while kill -0 $$ 2>/dev/null; do sudo -n -v 2>/dev/null; sleep 50; done ) &
  KEEPALIVE=$!
  trap 'kill "$KEEPALIVE" 2>/dev/null' EXIT
}

# --- install steps --------------------------------------------------------
install_deps() {
  local deps
  case $FAMILY in
    arch)
      local need=() p
      for p in $DEPS_ARCH base-devel; do pacman -Qq "$p" &>/dev/null || need+=("$p"); done
      if [[ $APP_KIND == python ]]; then
        for p in python-build python-installer python-setuptools python-wheel; do
          pacman -Qq "$p" &>/dev/null || need+=("$p")
        done
      fi
      if ((${#need[@]})); then
        info "Installing: ${need[*]}"
        run "Installing packages with pacman" sudo pacman -S --needed --noconfirm "${need[@]}"
      else
        ok "All required packages are already installed"
      fi
      return ;;
    debian) deps=$DEPS_DEBIAN ;;
    fedora) deps=$DEPS_FEDORA ;;
    suse)   deps=$DEPS_SUSE ;;
    *) warn "Unknown distribution: install these yourself if the app fails to start: $DEPS_DEBIAN"; return ;;
  esac
  [[ -z $deps ]] && { ok "No extra packages needed"; return; }
  info "Installing: $deps"
  # shellcheck disable=SC2086  # word splitting of the package list is intended
  case $FAMILY in
    debian) run "Installing packages with apt" sudo sh -c "apt-get update && apt-get install -y $deps" ;;
    fedora) run "Installing packages with dnf" sudo dnf install -y $deps ;;
    suse)   run "Installing packages with zypper" sudo zypper --non-interactive install $deps ;;
  esac
}

install_app_arch() {
  local build
  build=$(mktemp -d -t "$APP-build.XXXXXX")
  run "Bundling the source" "$SRC/packaging/arch/make-tarball.sh"
  ((DRY_RUN)) || cp "$SRC"/packaging/arch/PKGBUILD "$SRC"/packaging/arch/"$APP"-*.tar.gz "$build/"
  run "Building the package (makepkg)" sh -c "cd '$build' && makepkg -f --noconfirm"
  run "Installing the package with pacman" sh -c "sudo pacman -U --noconfirm '$build'/$APP-*.pkg.tar.zst"
  rm -rf "$build"
  info "Installed as a system package, so ${B}sudo pacman -R $APP${R} also removes it."
}

# install_file MODE SRC DEST : install one file and record it in the manifest
install_file() {
  run "Installing ${3}" sudo install -Dm"$1" "$2" "$3"
  INSTALLED+=("$3")
}

install_app_generic() {
  INSTALLED=()
  local wrapper f
  wrapper=$(mktemp)
  if [[ $APP_KIND == python ]]; then
    printf '#!/bin/sh\nPYTHONPATH="%s${PYTHONPATH:+:$PYTHONPATH}" exec python3 -m %s "$@"\n' \
      "$LIB_DIR" "$PY_MODULE" >"$wrapper"
    while IFS= read -r f; do
      install_file 644 "$SRC/$f" "$LIB_DIR/$f"
    done < <(cd "$SRC" && find "$PY_MODULE" -type f ! -path '*/__pycache__/*' ! -name '*.pyc' | sort)
    install_file 755 "$wrapper" "$PREFIX/bin/$APP"
  else
    install_file 755 "$SRC/$BINARY" "$PREFIX/bin/$APP"
  fi
  install_file 644 "$SRC/packaging/$APP.desktop" "$PREFIX/share/applications/$APP.desktop"
  install_file 644 "$SRC/packaging/$APP.svg" "$PREFIX/share/icons/hicolor/scalable/apps/$APP.svg"
  for f in "${UDEV_RULES[@]}"; do
    install_file 644 "$SRC/$f" "/etc/udev/rules.d/$(basename "$f")"
  done
  rm -f "$wrapper"
  if ((!DRY_RUN)); then
    printf '%s\n' "${INSTALLED[@]}" | sudo tee "$MANIFEST" >/dev/null
  fi
  run "Refreshing the app menu" sh -c 'update-desktop-database -q /usr/local/share/applications 2>/dev/null; gtk-update-icon-cache -q /usr/local/share/icons/hicolor 2>/dev/null; true'
}

reload_udev() {
  ((${#UDEV_RULES[@]})) || return 0
  run "Reloading udev rules" sudo udevadm control --reload
  run "Applying the rules to connected devices" sudo udevadm trigger --action=change
  run "Waiting for udev to finish" sudo udevadm settle
}

do_install() {
  TOTAL=4
  ((${#UDEV_RULES[@]})) && TOTAL=5
  banner "$APP_NAME installer" "$APP_DESC"
  ((DRY_RUN)) && printf '      %sDry run: nothing will be changed.%s\n' "$YEL" "$R"

  step "Checking your system"
  [[ $EUID -eq 0 ]] && fail "Run this as your normal user, not root (it will ask for sudo when needed)."
  detect_distro
  ok "Detected: ${PRETTY:-unknown} (${FAMILY})"
  command -v sudo >/dev/null || fail "sudo is required"
  ok "sudo is available"
  info "This will install:"
  local line
  for line in "${INSTALL_SUMMARY[@]}"; do info "  • $line"; done
  confirm "Continue?" || { echo "      Cancelled."; exit 0; }
  sudo_keepalive

  step "Installing dependencies"
  install_deps

  step "Installing $APP_NAME"
  if [[ $FAMILY == arch ]]; then install_app_arch; else install_app_generic; fi

  if ((${#UDEV_RULES[@]})); then
    step "Setting up device access (udev)"
    [[ $FAMILY == arch ]] && ok "udev rules installed by the package"
    reload_udev
  fi

  step "Checking the installation"
  post_install_check

  printf '\n%s%s✔ Done!%s\n' "$B" "$GRN" "$R"
  info "Open ${B}$APP_NAME${R} from your app menu, or run ${B}$APP${R}."
  info "To remove it later: ${B}$SRC/install.sh --uninstall${R}"
  ((DRY_RUN)) || info "${DIM}Install log: $LOG${R}"
}

do_uninstall() {
  TOTAL=2
  banner "$APP_NAME uninstaller" "Removes the app, its menu entry and anything else this installer added"
  detect_distro
  confirm "Remove $APP_NAME?" || { echo "      Cancelled."; exit 0; }
  sudo_keepalive

  step "Removing $APP_NAME"
  local found=0 f
  if command -v pacman >/dev/null && pacman -Qq "$APP" &>/dev/null; then
    run "Removing the package with pacman" sudo pacman -R --noconfirm "$APP"
    found=1
  fi
  if [[ -f $MANIFEST ]]; then
    while IFS= read -r f; do
      [[ -n $f ]] && run "Removing $f" sudo rm -f "$f"
    done <"$MANIFEST"
    run "Removing $LIB_DIR" sudo rm -rf "$LIB_DIR"
    found=1
  fi
  ((found)) || warn "$APP_NAME does not seem to be installed"

  step "Reloading the system"
  reload_udev
  run "Refreshing the app menu" sh -c 'update-desktop-database -q /usr/local/share/applications 2>/dev/null; true'
  printf '\n%s%s✔ Removed.%s\n' "$B" "$GRN" "$R"
}

((DRY_RUN)) && rm -f "$LOG"
if [[ $MODE == uninstall ]]; then do_uninstall; else do_install; fi
