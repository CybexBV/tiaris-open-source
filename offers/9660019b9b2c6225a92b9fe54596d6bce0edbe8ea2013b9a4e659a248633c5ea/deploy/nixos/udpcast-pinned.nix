{ pkgs }:

# Only the Nest appliance build still imports this (tiaris-nest
# nixos-appliance/default.nix); workstations no longer receive multicast.
# Delete it once the Nest drops its UDPcast sender.
#
# Ubuntu 26.04 also ships upstream 20120424. Keeping this derivation local
# avoids a moving or absent nixpkgs attribute and freezes the wire peer used by
# the Nest appliance's corresponding-source/SBOM contract.
pkgs.stdenv.mkDerivation {
  pname = "udpcast";
  version = "20120424";

  src = pkgs.fetchurl {
    url = "https://archive.ubuntu.com/ubuntu/pool/universe/u/udpcast/udpcast_20120424.orig.tar.gz";
    hash = "sha256-zpCQ74C2A1p0SptawzXmHJm6qSw5/1Mncmb7/Lg2RFo=";
  };

  nativeBuildInputs = [ pkgs.m4 pkgs.perl ];

  # Debian/Ubuntu's source package carries this build fix separately from the
  # upstream tarball. Modern libc no longer exposes fd_set transitively.
  postPatch = ''
    substituteInPlace console.h \
      --replace-fail '#endif /* __MINGW32__ */' $'#endif /* __MINGW32__ */\n\n#ifndef __MINGW32__\n#include <sys/select.h>\n#endif'
  '';

  configurePhase = ''
    runHook preConfigure
    ./configure --prefix="$out"
    runHook postConfigure
  '';

  buildPhase = ''
    runHook preBuild
    make udp-sender udp-receiver
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -D -m 0755 udp-sender "$out/bin/udp-sender"
    install -D -m 0755 udp-receiver "$out/bin/udp-receiver"
    install -D -m 0644 COPYING "$out/share/licenses/udpcast/COPYING"
    runHook postInstall
  '';

  meta = {
    description = "Multicast file transfer tool";
    homepage = "https://www.udpcast.linux.lu/";
    license = with pkgs.lib.licenses; [ gpl2Only bsd2 ];
    platforms = pkgs.lib.platforms.linux;
  };
}
