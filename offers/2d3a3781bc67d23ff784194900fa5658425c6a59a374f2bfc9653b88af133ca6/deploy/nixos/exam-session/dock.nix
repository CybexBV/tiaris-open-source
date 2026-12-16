# tiaris-exam-dock: the student dock of the GNOME Kiosk exam session
# (C/GTK4, dock.c + dock.css). Build: `pkgs.callPackage ./dock.nix { }`.
#
# The binary is a plain ELF with no wrapper, so `/proc/PID/exe` is exactly
# `passthru.executable`; the broker and the compositor match that path.
# Build-time defaults replace what a wrapper would set (each only when the
# session leaves it unset): GSETTINGS_SCHEMA_DIR (gsettings-desktop-schemas),
# GIO_EXTRA_MODULES (the dconf GSettings backend) and DCONF_PROFILE=gnomekiosk.
# The session must provide `passthru.sessionEnvironment`.
{
  lib,
  stdenv,
  pkg-config,
  glib,
  gtk4,
  json-glib,
  gsettings-desktop-schemas,
  dconf,
  extraCFlags ? [ ],
}:

stdenv.mkDerivation (finalAttrs: {
  pname = "tiaris-exam-dock";
  version = "0.1.0";

  dontUnpack = true;
  strictDeps = true;
  nativeBuildInputs = [
    pkg-config
    glib # glib-compile-resources
  ];
  buildInputs = [
    gtk4
    json-glib
  ];

  schemaDir = glib.getSchemaPath gsettings-desktop-schemas;
  gioModules = "${lib.getLib dconf}/lib/gio/modules";

  buildPhase = ''
    runHook preBuild
    cp ${./dock.css} dock.css
    cat > dock.gresource.xml <<'EOF'
    <?xml version="1.0" encoding="UTF-8"?>
    <gresources>
      <gresource prefix="/com/tiaris/ExamDock">
        <file>dock.css</file>
      </gresource>
    </gresources>
    EOF
    glib-compile-resources --generate-source --target=dock-resources.c dock.gresource.xml
    test -f "$schemaDir/gschemas.compiled"
    test -f "$gioModules/libdconfsettings.so"
    $CC -std=gnu11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror \
      -DTIARIS_DOCK_SCHEMA_DIR="\"$schemaDir\"" \
      -DTIARIS_DOCK_GIO_MODULES="\"$gioModules\"" \
      ${lib.escapeShellArgs extraCFlags} \
      ${./dock.c} dock-resources.c -o tiaris-exam-dock \
      $(pkg-config --cflags --libs gtk4 json-glib-1.0)
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -Dm0555 tiaris-exam-dock "$out/bin/tiaris-exam-dock"
    runHook postInstall
  '';

  passthru = {
    # The resolved ELF that /proc/PID/exe shows for the dock process.
    executable = "${finalAttrs.finalPackage}/bin/tiaris-exam-dock";
    # Arguments: [ "--height" "<policy dock height>" ] (default 56).
    defaultHeight = 56;
    # What the session unit must set (the dock fills in everything else).
    sessionEnvironment = [
      "WAYLAND_DISPLAY" # Kiosk's socket, e.g. wayland-0
      "XDG_RUNTIME_DIR" # directory holding WAYLAND_DISPLAY
      "DBUS_SESSION_BUS_ADDRESS" # private session bus: dconf writes, AT-SPI
    ];
    inherit (finalAttrs) schemaDir gioModules;
  };

  meta = {
    description = "Student dock for the Tiaris exam session (decides nothing; asks the broker)";
    license = lib.licenses.gpl2Plus;
    mainProgram = "tiaris-exam-dock";
    platforms = lib.platforms.linux;
  };
})
