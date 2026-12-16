{ pkgs, browserManaged ? true, port ? 3128 }:
let
  parsed.browserManaged = browserManaged;
  egressObject = pkgs.runCommand "tiaris-exam-egress.bpf.o" { nativeBuildInputs = [ pkgs.llvmPackages.clang-unwrapped ]; } ''
    clang -O2 -g -target bpf -D__TARGET_ARCH_x86 -DPROXY_PORT=${toString (if parsed.browserManaged then port else 0)} \
      -I${pkgs.libbpf}/include -I${pkgs.linuxHeaders}/include \
      -c ${./exam/egress.bpf.c} -o "$out"
  '';
  connectObjects = pkgs.runCommand "tiaris-exam-connect-bpf" { nativeBuildInputs = [ pkgs.llvmPackages.clang-unwrapped ]; } ''
    mkdir -p "$out"
    for family in 4 6; do
      clang -O2 -g -target bpf -D__TARGET_ARCH_x86 -DCONNECT_FAMILY="$family" \
        -DPROXY_PORT=${toString (if parsed.browserManaged then port else 0)} \
        -I${pkgs.libbpf}/include -I${pkgs.linuxHeaders}/include \
        -c ${./exam/egress.bpf.c} -o "$out/connect$family.o"
    done
  '';
in { inherit egressObject connectObjects; }
