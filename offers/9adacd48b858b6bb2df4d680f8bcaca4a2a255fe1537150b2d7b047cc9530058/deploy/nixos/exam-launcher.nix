{ pkgs }:
pkgs.runCommand "tiaris-exam-launcher" { } ''
    mkdir -p "$out/share/gnome-shell/extensions/exam-launcher@tiaris.com"
    cp ${./exam/launcher/metadata.json} "$out/share/gnome-shell/extensions/exam-launcher@tiaris.com/metadata.json"
    cp ${./exam/launcher/extension.js} "$out/share/gnome-shell/extensions/exam-launcher@tiaris.com/extension.js"
  ''
