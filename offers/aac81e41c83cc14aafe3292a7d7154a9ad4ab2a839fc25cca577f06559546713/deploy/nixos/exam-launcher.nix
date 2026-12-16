{ pkgs }:
pkgs.runCommand "tiaris-exam-launcher" { } ''
    mkdir -p "$out/share/gnome-shell/extensions/exam-launcher@tiaris.com"
    cp ${./exam/launcher/metadata.json} ${./exam/launcher/extension.js} "$out/share/gnome-shell/extensions/exam-launcher@tiaris.com/"
  ''
