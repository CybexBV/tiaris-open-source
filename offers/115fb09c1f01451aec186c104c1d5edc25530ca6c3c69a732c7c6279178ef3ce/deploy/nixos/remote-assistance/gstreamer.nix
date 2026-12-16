{ pkgs }:

let
  bad = pkgs.gst_all_1.gst-plugins-bad;
  # The helper's ICE agent. Its nicesrc/nicesink plugin and webrtcbin's
  # ICE library must load this same build (see tiaris-assist-package.nix).
  libnice = pkgs.libnice.overrideAttrs (old: {
    patches = (old.patches or [ ]) ++ [
      ./gstreamer-patches/libnice-response-pair.patch
    ];
  });
in
# Upstream fixes adapted for the 1.26.11 tarball.
# Only the helper imports this package.
assert bad.version == "1.26.11";
assert pkgs.libnice.version == "0.1.22";
(bad.override { enableDocumentation = false; inherit libnice; }).overrideAttrs (old: {
  patches = (old.patches or [ ]) ++ [
    ./gstreamer-patches/12052.patch # GStreamer-SA-2026-0061
    ./gstreamer-patches/12053.patch # GStreamer-SA-2026-0062
    ./gstreamer-patches/close-turn-on-finalize.patch
  ];
  passthru = (old.passthru or { }) // { inherit libnice; };
})
