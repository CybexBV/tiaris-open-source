{ pkgs }:
let
  avahiPidOwnerPatch = pkgs.writeText "avahi-pid-owner.patch" ''
    --- a/avahi-daemon/main.c
    +++ b/avahi-daemon/main.c
    @@ -1661,2 +1661,10 @@ int main(int argc, char *argv[]) {
    +        /* Stale PID cleanup must run as the runtime directory owner. */
    +        if ((pid = daemon_pid_file_is_running()) >= 0) {
    +            avahi_log_error("Daemon already running on PID %u", pid);
    +            if (config.daemonize)
    +                daemon_retval_send(1);
    +            goto finish;
    +        }
    +
             if (daemon_pid_file_create() < 0) {
                 avahi_log_error("Failed to create PID file: %s", strerror(errno));
  '';
in
(pkgs.avahi.overrideAttrs (old: {
        # Keep all upstream package patches; reject changed startup context.
        postPatch = (old.postPatch or "") + ''
          patch --fuzz=0 -p1 < ${avahiPidOwnerPatch}
        '';
      }))
