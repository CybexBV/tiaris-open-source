# GNOME Kiosk (50.1 on Mutter 50, 51.0 on Mutter 51) with the Tiaris Exam v3 patch set (tiaris-exam-kiosk.c,
# wired in by patch-kiosk.py). The compositor of the exam session; see
# var/exam-kiosk-native-apps/plan.md sections 1.3, 2.5 and 4.
#
# Built against the pinned Mutter WITHOUT any overlay: callPackage of the
# by-name Mutter file from the same nixpkgs (pkgs.path, no second nixpkgs
# evaluation, no fetch). The Classroom overlay patches `pkgs.mutter`, so on a
# Classroom machine `pkgs.mutter` is a different derivation; this one is the
# cache.nixos.org Mutter on every configuration and Kiosk has a single build.
#
# Runtime contract (what the session must provide):
#   argv     gnome-kiosk --no-x11 --wayland-display wayland-0 (no command)
#   env      XDG_RUNTIME_DIR=/run/tiaris-exam/sockets, XDG_CONFIG_HOME
#            root-owned and read-only, DCONF_PROFILE=gnomekiosk (Kiosk forces
#            it), DBUS_SESSION_BUS_ADDRESS of the private bus, logind seat
#            access to DRM and input devices (PAMName + TTYPath on tty1)
#   broker   root listener on /run/tiaris-exam/broker.sock (plan 2.5)
#   exec     bin/gnome-kiosk is a compiled wrapper (no shell) that prefixes
#            XDG_DATA_DIRS (GSettings schemas) and GIO_EXTRA_MODULES (dconf)
#            and execs passthru.executable; Landlock must allow both
#            (passthru.executables)
#   dconf    the a11y shortcuts write their keys through dconf-service, which
#            needs a writable user database (not Kiosk's read-only
#            XDG_CONFIG_HOME); those keys must stay unlocked
{ lib, stdenv, callPackage, path, fetchurl, meson, ninja, pkg-config, gettext, glib, desktop-file-utils
, dconf, gnome-desktop, ibus, gsettings-desktop-schemas, systemd, gdk-pixbuf, json-glib, python3
, makeBinaryWrapper, libglycin }:
let
  mutter = callPackage (path + "/pkgs/by-name/mu/mutter/package.nix") { };
  sources = [ ./tiaris-exam-kiosk.c ./patch-kiosk.py ];
  lineCount = file: lib.length (lib.splitString "\n" (lib.removeSuffix "\n" (builtins.readFile file)));
  schemas = map glib.getSchemaDataDirPath [ gsettings-desktop-schemas mutter ];
  # Kiosk links one libmutter API version: its release follows Mutter's
  # (NixOS 26.05 has Mutter 50, 26.11 Mutter 51).
  release = {
    "50" = { version = "50.1"; hash = "sha256-hitH2Rky0KcoUczR8a0ytAsRxQZlbymsCSFfxYJbQvM="; };
    "51" = { version = "51.0"; hash = "sha256-RDwtsbkwf/gMfTvKWwypxp1mmsK8iqb0UdAo6Am8Qz0="; };
  }.${lib.versions.major mutter.version} or (throw "tiaris-exam-kiosk: no GNOME Kiosk release for Mutter ${mutter.version}");
in
stdenv.mkDerivation (finalAttrs: {
  pname = "tiaris-exam-kiosk";
  inherit (release) version;

  src = fetchurl {
    url = "https://download.gnome.org/sources/gnome-kiosk/${lib.versions.major finalAttrs.version}/gnome-kiosk-${finalAttrs.version}.tar.xz";
    inherit (release) hash;
  };

  nativeBuildInputs = [ meson ninja pkg-config gettext glib desktop-file-utils dconf python3 makeBinaryWrapper ];
  # Mutter's pkg-config files list its private dependencies (lcms2, ...).
  buildInputs = [ mutter gnome-desktop ibus gsettings-desktop-schemas systemd gdk-pixbuf json-glib glib ]
    ++ mutter.buildInputs
    # Kiosk 51 loads backgrounds through glycin.
    ++ lib.optional (lib.versionAtLeast finalAttrs.version "51") libglycin;

  mesonFlags = [ "-Dkiosk-script=false" "-Dsearch-app=false" ];

  postPatch = ''
    cp ${./tiaris-exam-kiosk.c} compositor/tiaris-exam-kiosk.c
    python3 ${./patch-kiosk.py}
    # No schemas, icons or desktop database are installed into $out.
    substituteInPlace meson.build \
      --replace-fail "gtk_update_icon_cache: true" "gtk_update_icon_cache: false" \
      --replace-fail "glib_compile_schemas: true" "glib_compile_schemas: false" \
      --replace-fail "update_desktop_database: true" "update_desktop_database: false"
  '';

  # Upstream session files describe a GDM/gnome-session Kiosk, never the exam
  # session; drop them with the example window configuration.
  postInstall = ''
    rm -r $out/share/applications $out/share/gnome-kiosk/window-config.ini
    rm -rf $out/lib $out/share/xsessions $out/share/wayland-sessions $out/share/gnome-session
  '';

  postFixup = ''
    wrapProgram $out/bin/gnome-kiosk --prefix XDG_DATA_DIRS : ${lib.concatStringsSep ":" schemas} \
      --prefix GIO_EXTRA_MODULES : ${lib.getLib dconf}/lib/gio/modules
  '';

  passthru = {
    inherit mutter;
    # The ELF /proc/PID/exe shows for the running compositor.
    executable = "${finalAttrs.finalPackage}/bin/.gnome-kiosk-wrapped";
    executables = [ "${finalAttrs.finalPackage}/bin/gnome-kiosk" "${finalAttrs.finalPackage}/bin/.gnome-kiosk-wrapped" ];
    # Tiaris-authored lines (C file + patcher); the contract limits them to 1,000.
    patchLines = lib.foldl' (sum: file: sum + lineCount file) 0 sources;
    patcher = ./patch-kiosk.py;
  };

  meta = {
    description = "GNOME Kiosk compositor with the Tiaris exam admission, dock and confinement patches";
    homepage = "https://gitlab.gnome.org/GNOME/gnome-kiosk";
    license = lib.licenses.gpl2Plus;
    platforms = lib.platforms.linux;
    mainProgram = "gnome-kiosk";
  };
})
