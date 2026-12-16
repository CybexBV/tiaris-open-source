{ pkgs }:
let
  atspiPolicy = pkgs.runCommand "tiaris-exam-atspi-bus.conf" { } ''
    upstream=${pkgs.at-spi2-core}/share/defaults/at-spi2/accessibility.conf
    echo "1cbb2dc24fd0c1f42e19c74640db381a54e675006813b59c91158d114994d869  -" > expected
    sed "s|${pkgs.at-spi2-core}|@out@|g" "$upstream" | sha256sum -c expected
    grep -qx '</busconfig>' "$upstream"
    sed '/^<\/busconfig>$/d' "$upstream" > "$out"
    cat >> "$out" <<'EOF'
      <!-- Tiaris Exam: no client changes the activation environment or monitors the bus. -->
      <policy context="mandatory">
        <deny send_member="UpdateActivationEnvironment" send_path="*"/>
        <deny send_member="BecomeMonitor" send_path="*"/>
        <deny receive_type="method_call" eavesdrop="true"/>
        <deny receive_type="method_return" eavesdrop="true"/>
        <deny receive_type="error" eavesdrop="true"/>
        <deny receive_type="signal" eavesdrop="true"/>
      </policy>
    </busconfig>
    EOF
  '';
  # Only the policy path differs from the pinned build; the build fails if
  # either replacement finds nothing.
  atspiCore = pkgs.at-spi2-core.overrideAttrs (old: {
    postPatch = (old.postPatch or "") + ''
      substituteInPlace bus/at-spi-bus-launcher.c \
        --replace-fail '"--config-file=" SYSCONFDIR "/at-spi2/accessibility.conf"' '"--config-file=${atspiPolicy}"' \
        --replace-fail '"--config-file=" DATADIR "/defaults/at-spi2/accessibility.conf"' '"--config-file=${atspiPolicy}"'
    '';
  });
in atspiCore
