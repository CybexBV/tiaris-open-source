{ lib, stdenv, pkg-config, gtk3, json-glib }:
stdenv.mkDerivation {
  pname = "tiaris-classroom-student";
  version = "0.1.0";
  src = ./classroom-desktop/student.c;
  dontUnpack = true;
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ gtk3 json-glib ];
  buildPhase = ''
    $CC -D_GNU_SOURCE -Wall -Wextra -Werror -O2 "$src" -o tiaris-classroom-student $(pkg-config --cflags --libs gtk+-3.0 json-glib-1.0)
  '';
  installPhase = ''
    mkdir -p "$out/bin"
    cp tiaris-classroom-student "$out/bin/"
  '';
  meta.license = lib.licenses.gpl2Plus;
}
