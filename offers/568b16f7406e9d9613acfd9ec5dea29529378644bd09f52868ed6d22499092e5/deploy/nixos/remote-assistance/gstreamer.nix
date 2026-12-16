{ pkgs }:

let
  bad = pkgs.gst_all_1.gst-plugins-bad;
in
# Upstream fixes adapted for the 1.26.11 tarball.
# Only the helper imports this package.
assert bad.version == "1.26.11";
(bad.override { enableDocumentation = false; }).overrideAttrs (old: {
  patches = (old.patches or [ ]) ++ [
    ./gstreamer-patches/12052.patch # GStreamer-SA-2026-0061
    ./gstreamer-patches/12053.patch # GStreamer-SA-2026-0062
    ./gstreamer-patches/close-turn-on-finalize.patch
  ];
})
