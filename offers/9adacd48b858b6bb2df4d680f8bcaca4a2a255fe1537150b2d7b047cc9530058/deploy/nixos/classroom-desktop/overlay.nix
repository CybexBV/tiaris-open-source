final: previous: {
      mutter = previous.mutter.overrideAttrs (old: {
        nativeBuildInputs = (old.nativeBuildInputs or []) ++ [ final.python3 ];
        buildInputs = (old.buildInputs or []) ++ [ final.json-glib ];
        postPatch = (old.postPatch or "") + ''
          cp ${./mutter-input-filter.h} src/core/tiaris-classroom-input-filter.h
          ${final.python3}/bin/python3 ${./patch-mutter.py}
        '';
      });
    }
