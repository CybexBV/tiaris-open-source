{ pkgs }:

let
  bad = pkgs.gst_all_1.gst-plugins-bad;
  # The helper's ICE agent. Its nicesrc/nicesink plugin and webrtcbin's
  # ICE library must load this same build (see tiaris-assist-package.nix).
  libnice = pkgs.libnice.overrideAttrs (old: {
    patches = (old.patches or [ ]) ++ [
      ./gstreamer-patches/libnice-response-pair.patch
    ];
    # Every Nest builds this package, so a flaky upstream test fails Blueprint
    # builds: test-io-stream-closing-write crashed once on a busy Nest
    # (SIGSEGV, 9 December 2026) and passed on the retry. It tests stream
    # shutdown, which the patch does not touch; upstream drops its own flaky
    # tests the same way. --replace-fail stops the build when the list moves.
    postPatch = (old.postPatch or "") + ''
      substituteInPlace tests/meson.build \
        --replace-fail "'test-io-stream-closing-write'," ""
    '';
  });
  # Upstream fixes adapted per GStreamer release; only the helper imports this
  # package. NixOS 26.05 has 1.26.11 and libnice 0.1.22, 26.11 1.28.9 and
  # libnice 0.1.24 (1.28.9 already carries both security fixes). Any other
  # release stops the build until its patches are reviewed.
  patches = {
    "1.26.11" = [
      ./gstreamer-patches/12052.patch # GStreamer-SA-2026-0061
      ./gstreamer-patches/12053.patch # GStreamer-SA-2026-0062
      ./gstreamer-patches/close-turn-on-finalize.patch
    ];
    "1.28.9" = [
      ./gstreamer-patches/close-turn-on-finalize-1.28.patch
    ];
  }.${bad.version} or (throw "remote assistance: no reviewed patches for gst-plugins-bad ${bad.version}");
in
assert pkgs.lib.elem pkgs.libnice.version [ "0.1.22" "0.1.24" ];
(bad.override { enableDocumentation = false; inherit libnice; }).overrideAttrs (old: {
  patches = (old.patches or [ ]) ++ patches;
  passthru = (old.passthru or { }) // { inherit libnice; };
})
