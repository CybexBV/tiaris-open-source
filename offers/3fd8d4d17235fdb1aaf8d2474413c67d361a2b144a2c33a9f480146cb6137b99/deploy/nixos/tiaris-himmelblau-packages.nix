{ pkgs, lib ? pkgs.lib }:

# Himmelblau: Microsoft Entra ID workstation login through himmelblaud.
#
# Kept separate from tiaris-authd-packages.nix on purpose. The two share no
# upstream, no build system, and no license lineage, and each is inlined into
# the self-contained Nest desktop module by an exact string substitution --
# one file per substitution keeps that mapping legible.
#
# GPL-3.0-or-later. The derivation below is adapted from upstream's own Nix
# package, which makes it a derived work of a GPL expression: it belongs in
# the source-offer repo alongside the binaries we convey. See
# docs/gpl-source-offer.md in the Manage repository.
#
# We build only the login path. Upstream's package also builds the SSO broker,
# the O365 launchers, and the QR greeter, which drag in nodejs and
# teams-for-linux for functionality no Tiaris workstation uses.

let
  version = "4.0.11";
  src = pkgs.fetchgit {
    url = "https://github.com/himmelblau-idm/himmelblau.git";
    # Tag 4.0.11. No .gitmodules at this rev, so no fetchSubmodules.
    rev = "aee89a7c627082bdf3a29ecdf3258fef46d6d430";
    hash = "sha256-4+tET2DESgDRZL21QT1/uF9RQe4N9VQaB2UUoMRPRVg=";
  };

  # Three upstream fixes that no release has yet. Production code only: upstream
  # carries their tests. Drop them with the first release that contains them.
  #
  # - Pull request 1786. With a password-only console, Microsoft can accept the
  #   password and still demand a second step for the computer's own token.
  #   4.0.11 then refuses the sign-in instead of asking for that second step, so
  #   nobody with multifactor sign-in gets past the login screen.
  # - Pull request 2033. The password only unlocked the GNOME keyring when the
  #   prompt was in English.
  # - Pull request 2082. A network failure during a sign-in could lock up the
  #   daemon, and with it every later sign-in on that computer.
  #
  # And five changes of Tiaris's own, which upstream does not have:
  #
  # - The first sign-in after the network went away (a laptop that left school)
  #   was refused with "Network outage detected", and only the next one used the
  #   remembered password. It uses it at once (resolver.rs).
  # - A refusal told people to ignore a password prompt of pam_unix. Behind the
  #   login rules of tiaris-himmelblau.nix no such prompt follows.
  # - People of the first domain are known by the part before the @, also when
  #   the computer has an account or a group of that name. They then got its
  #   rights, and the local administrator lost theirs. They keep their whole
  #   address, and type it (config.rs).
  # - A PIN somebody had set still opened the computer without the internet after
  #   PINs were switched off (idprovider/common.rs).
  # - Whoever pulled the cable while the password was asked could still use a
  #   remembered one after offline sign-in was switched off (resolver.rs).
  #
  # deploy/nixos/tests/directory_sign_in_vm_test.nix signs in through all eight.
  fixes = pkgs.writeText "himmelblau-fixes.patch" ''
    --- a/src/common/src/auth.rs
    +++ b/src/common/src/auth.rs
    @@ -73,6 +73,12 @@ pub trait MessagePrinter: Send + Sync {
         fn print_error(&self, msg: &str);
         fn prompt_echo_on(&self, prompt: &str) -> Option<String>;
         fn prompt_echo_off(&self, prompt: &str) -> Option<String>;
    +    /// Prompt for a password or PIN to pass to the keyring after successful authentication.
    +    /// Callers select credentials by authentication step, never by translated prompt text.
    +    /// MFA codes, confirmations and other hidden input must use `prompt_echo_off`.
    +    fn prompt_keyring_secret(&self, prompt: &str) -> Option<String> {
    +        self.prompt_echo_off(prompt)
    +    }
     }

     pub const DAEMON_START_WAIT_MESSAGE: &str = "Himmelblau authentication is starting, please wait...";
    @@ -125,7 +131,7 @@ async fn fido_status_check(
                     msg_printer.print_text(&format!("[FIDO_TOUCH] {}", presence_prompt));
                 }
                 Ok(StatusUpdate::PinUvError(StatusPinUv::PinRequired(sender))) => {
    -                match msg_printer.prompt_echo_off(&(tr("Fido PIN:") + " ")) {
    +                match msg_printer.prompt_keyring_secret(&(tr("Fido PIN:") + " ")) {
                         Some(pin) => {
                             sender.send(Pin::new(&pin)).expect("Failed to send PIN");
                             continue;
    @@ -146,7 +152,7 @@ async fn fido_status_check(
                     });
                     let msg = tr_fmt("Wrong PIN! {message}", &[("message", detail)]);
                     msg_printer.print_text(&msg);
    -                match msg_printer.prompt_echo_off(&(tr("Fido PIN:") + " ")) {
    +                match msg_printer.prompt_keyring_secret(&(tr("Fido PIN:") + " ")) {
                         Some(pin) => {
                             sender.send(Pin::new(&pin)).expect("Failed to send PIN");
                             continue;
    @@ -660,7 +666,7 @@ pub fn fido_auth_with_qr_bluetooth(
     macro_rules! pam_fail {
         ($msg_printer:expr, $msg:expr, $ret:expr) => {{
             $msg_printer.print_text(&$crate::i18n::tr_fmt(
    -            "{code}: {message}\nIf you are now prompted for a password from pam_unix, please disregard the prompt, go back and try again.",
    +            "{message}",
                 &[
                     ("code", format!("{:?}", $ret)),
                     ("message", $crate::i18n::translate_external_message(&$msg)),
    @@ -918,7 +924,7 @@ fn handle_pam_auth_response_password(
                 (true, Some(long_prompt)) => format!("{}\n{}", long_prompt, prompt),
                 _ => prompt,
             };
    -        match state.msg_printer.prompt_echo_off(&prompt) {
    +        match state.msg_printer.prompt_keyring_secret(&prompt) {
                 Some(cred) => cred,
                 None => {
                     debug!("no password");
    @@ -1058,7 +1064,10 @@ fn handle_pam_auth_response_setup_pin(state: &AuthenticateState, msg: &str) -> P
         let mut confirm;
         loop {
             state.msg_printer.print_text(&msg);
    -        pin = match state.msg_printer.prompt_echo_off(&(tr("New PIN:") + " ")) {
    +        pin = match state
    +            .msg_printer
    +            .prompt_keyring_secret(&(tr("New PIN:") + " "))
    +        {
                 Some(cred) => {
                     if cred.len() < state.cfg.get_hello_pin_min_length() {
                         state.msg_printer.print_text(&tr_fmt(
    @@ -1140,7 +1149,7 @@ fn handle_pam_auth_response_pin(state: &mut AuthenticateState) -> PamWhatNext {
                 .print_text(&i18n::translate_external_message(
                     &state.cfg.get_hello_pin_prompt(),
                 ));
    -        match state.msg_printer.prompt_echo_off(&(tr("PIN:") + " ")) {
    +        match state.msg_printer.prompt_keyring_secret(&(tr("PIN:") + " ")) {
                 Some(cred) if !cred.is_empty() => cred,
                 None => {
                     debug!("no pin");
    @@ -1320,3 +1329,3 @@ fn handle_pam_auth_response_change_password(state: &AuthenticateState, msg: &str
                 .msg_printer
    -            .prompt_echo_off(&(tr("New password:") + " "))
    +            .prompt_keyring_secret(&(tr("New password:") + " "))
             {
    --- a/src/common/src/config.rs
    +++ b/src/common/src/config.rs
    @@ -399,6 +399,19 @@
         Ok(())
     }
     
    +/// Whether the computer has an account or a group of its own with this name.
    +/// Rights are given by name, so nobody from the directory may get such a name.
    +fn is_local_name(name: &str) -> bool {
    +    ["/etc/passwd", "/etc/group"].iter().any(|path| {
    +        std::fs::read(path).map_or(true, |entries| {
    +            String::from_utf8_lossy(&entries)
    +                .lines()
    +                .filter_map(|entry| entry.split(':').next())
    +                .any(|local| local.eq_ignore_ascii_case(name))
    +        })
    +    })
    +}
    +
     impl HimmelblauConfig {
         pub fn new(config_path: Option<&str>) -> Result<HimmelblauConfig, String> {
             let mut sconfig = Ini::new();
    @@ -1006,7 +1019,11 @@
                     }
                 }
             }
    -        if cn_name_mapping && !account_id.contains('@') && !domains.is_empty() {
    +        if cn_name_mapping
    +            && !account_id.contains('@')
    +            && !domains.is_empty()
    +            && !is_local_name(account_id)
    +        {
                 return Some(format!("{}@{}", account_id, domains[0]));
             }
             Some(account_id.to_string())
    @@ -1035,7 +1052,10 @@
                         res = upn.to_string();
                     }
                 // Only perform cn name mapping for the primary domain
    -            } else if self.get_cn_name_mapping() && primary == domain.to_lowercase() {
    +            } else if self.get_cn_name_mapping()
    +                && primary == domain.to_lowercase()
    +                && !is_local_name(name)
    +            {
                     res = name.to_string();
                 } else {
                     res = upn.to_string();
    --- a/src/common/src/idprovider/common.rs
    +++ b/src/common/src/idprovider/common.rs
    @@ -579,7 +579,12 @@
     #[macro_export]
     macro_rules! impl_himmelblau_offline_auth_init {
         ($self:ident, $account_id:expr, $service:expr, $no_hello_pin:ident, $keystore:expr, $password_auth:expr) => {{
    -        let hello_key = $self.fetch_hello_key($account_id, $keystore).ok();
    +        // A PIN that was set here before is no way in once PINs are off.
    +        let hello_enabled = $self.config.lock().await.get_enable_hello();
    +        let hello_key = $self
    +            .fetch_hello_key($account_id, $keystore)
    +            .ok()
    +            .filter(|_| hello_enabled);
             let (
                 sfa_enabled,
                 hello_pin_retry_count,
    --- a/src/common/src/idprovider/himmelblau.rs
    +++ b/src/common/src/idprovider/himmelblau.rs
    @@ -248,6 +248,34 @@ fn is_mfa_required_for_enrollment(e: &MsalError) -> bool {
         }
     }

    +// Do not turn a mixed response containing another policy/device failure into an
    +// MFA retry. Enrollment keeps its existing error handling above.
    +fn is_mfa_required_for_token(e: &MsalError) -> bool {
    +    match e {
    +        MsalError::AcquireTokenFailed(resp) => {
    +            !resp.error_codes.is_empty()
    +                && resp
    +                    .error_codes
    +                    .iter()
    +                    .all(|code| MFA_REQUIRED_FOR_ENROLLMENT.contains(code))
    +        }
    +        _ => is_mfa_required_for_enrollment(e),
    +    }
    +}
    +
    +// The caller may escape the password-only path on an MFA demand. An empty
    +// callback preserves the error, which is essential after MFA has already run.
    +// Evaluate the request before the callback so no client lock is held by it.
    +macro_rules! on_token_mfa_required {
    +    ($result:expr, $on_mfa_required:block) => {{
    +        let result = $result;
    +        if matches!(&result, Err(e) if is_mfa_required_for_token(e)) {
    +            $on_mfa_required
    +        }
    +        result
    +    }};
    +}
    +
     fn password_change_required(
         cred_handler: &mut AuthCredHandler,
         old_cred: String,
    @@ -1781,17 +1809,30 @@ impl IdProvider for HimmelblauProvider {
                             None,
                         )
                         .await;
    +                // Error fallbacks can call fake_user!, which locks the broker again.
    +                // Bind each exchange result before handling it so its guard is dropped.
                     match mtoken {
                         Ok(val) => val,
                         Err(MsalError::RequestFailed(_)) => {
                             // Retry on network failure, as these can be rather common
                             tokio::time::sleep(Duration::from_millis(500)).await;
    +                        let retry_result = self
    +                            .client
    +                            .lock()
    +                            .await
    +                            .exchange_prt_for_access_token(
    +                                &prt,
    +                                scopes,
    +                                None,
    +                                client_id,
    +                                tpm,
    +                                machine_key,
    +                                None,
    +                                None,
    +                            )
    +                            .await;
                             net_down_check!(
    -                            self.client
    -                                .lock()
    -                                .await
    -                                .exchange_prt_for_access_token(&prt, scopes, None, client_id, tpm, machine_key, None, None)
    -                                .await,
    +                            retry_result,
                                 Err(e) => {
                                     error!("{:?}", e);
                                     // Never return IdpError::NotFound. This deletes the existing
    @@ -1811,7 +1852,7 @@ impl IdProvider for HimmelblauProvider {
                                 "Consent not granted for Graph API access. \
                                    Retrying token exchange without Graph API scopes."
                             );
    -                        match self
    +                        let retry_result = self
                                 .client
                                 .lock()
                                 .await
    @@ -1825,8 +1866,8 @@ impl IdProvider for HimmelblauProvider {
                                     None,
                                     None,
                                 )
    -                            .await
    -                        {
    +                            .await;
    +                        match retry_result {
                                 Ok(val) => val,
                                 Err(e) => {
                                     error!("{:?}", e);
    @@ -1847,7 +1888,7 @@ impl IdProvider for HimmelblauProvider {
                                  Retrying with default app ID.",
                                 err_resp.error_description
                             );
    -                        match self
    +                        let retry_result = self
                                 .client
                                 .lock()
                                 .await
    @@ -1861,8 +1902,8 @@ impl IdProvider for HimmelblauProvider {
                                     None,
                                     None,
                                 )
    -                            .await
    -                        {
    +                            .await;
    +                        match retry_result {
                                 Ok(val) => val,
                                 Err(e) => {
                                     error!("{:?}", e);
    @@ -1880,7 +1921,7 @@ impl IdProvider for HimmelblauProvider {
                                 "AADSTS error with Edge Browser app. \
                                  Retrying with default app ID."
                             );
    -                        match self
    +                        let retry_result = self
                                 .client
                                 .lock()
                                 .await
    @@ -1894,8 +1935,8 @@ impl IdProvider for HimmelblauProvider {
                                     None,
                                     None,
                                 )
    -                            .await
    -                        {
    +                            .await;
    +                        match retry_result {
                                 Ok(val) => val,
                                 Err(e) => {
                                     error!("{:?}", e);
    @@ -2381,7 +2422,12 @@ impl IdProvider for HimmelblauProvider {
                 };
             }
             macro_rules! enroll_and_obtain_enrolled_token {
    +            // Only PasswordFirst opts into the downstream MFA transition. In
    +            // particular, a repeated demand after MFA completion must deny.
                 ($token:ident, $cred:expr) => {{
    +                enroll_and_obtain_enrolled_token!($token, $cred, {})
    +            }};
    +            ($token:ident, $cred:expr, $on_mfa_required:block) => {{
                     if !self.is_domain_joined(keystore).await {
                         debug!("Device is not enrolled. Enrolling now.");
                         if let Err(e) = self.join_domain(tpm, &$token, keystore, machine_key).await {
    @@ -2504,10 +2550,20 @@ impl IdProvider for HimmelblauProvider {
                             machine_key,
                         )
                         .await;
    +                let mtoken2 = on_token_mfa_required!(mtoken2, $on_mfa_required);
                     net_down_check!(mtoken2,
                         Ok(token) => token,
                         Err(e) => {
                             error!("{:?}", e);
    +                        // If the caller did not opt into the password-only
    +                        // escape, MFA is still required. Do not try a different
    +                        // client to work around that demand after MFA completion.
    +                        if is_mfa_required_for_token(&e) {
    +                            return Ok((
    +                                AuthResult::Denied(msal_error_to_user_message(&e)),
    +                                AuthCacheAction::None,
    +                            ));
    +                        }
                             match e {
                                 MsalError::AcquireTokenFailed(err_resp) => {
                                     if err_resp.error_codes.contains(&DEVICE_AUTH_FAIL) {
    @@ -2595,7 +2651,7 @@ impl IdProvider for HimmelblauProvider {
                                         "AADSTS error with Edge Browser app. \
                                          Retrying with default app ID."
                                     );
    -                                match self.client
    +                                let retry = self.client
                                         .lock()
                                         .await
                                         .acquire_token_by_refresh_token(
    @@ -2606,8 +2662,8 @@ impl IdProvider for HimmelblauProvider {
                                             tpm,
                                             machine_key,
                                         )
    -                                    .await
    -                                {
    +                                    .await;
    +                                match on_token_mfa_required!(retry, $on_mfa_required) {
                                         Ok(token) => token,
                                         Err(e) => {
                                             error!("{:?}", e);
    @@ -3884,10 +3940,18 @@ impl IdProvider for HimmelblauProvider {
                     let mut mfa_confirmed_required = ropc_result.is_some();

                     match ropc_result {
    -                    Some(Ok(token)) => {
    -                        // Password validated and no MFA required - return success
    -                        debug!("ROPC succeeded - no MFA required");
    -                        let token2 = enroll_and_obtain_enrolled_token!(token, Some(cred.clone()));
    +                    Some(Ok(token)) => 'password_only: {
    +                        // ROPC can succeed while the enrolled-token request still requires MFA.
    +                        debug!("ROPC succeeded - checking enrolled-token requirements");
    +                        let token2 = enroll_and_obtain_enrolled_token!(
    +                            token,
    +                            Some(cred.clone()),
    +                            {
    +                                info!("Enrolled-token acquisition requires MFA; continuing with ForceMFA.");
    +                                // Do not validate or cache the password-only token after this demand.
    +                                break 'password_only;
    +                            }
    +                        );
                             return match self.token_validate(account_id, &token2, None).await {
                                 Ok(AuthResult::Success { token }) => {
                                     let action =
    --- a/src/common/src/resolver.rs
    +++ b/src/common/src/resolver.rs
    @@ -4416,6 +4416,26 @@
                 };
     
                 match online_result {
    +                // A network that went away since the last check comes back as a
    +                // refusal. Start offline then, as the next attempt would.
    +                Ok((AuthRequest::InitDenied { .. }, _))
    +                    if !force_reauth
    +                        && matches!(
    +                            self.get_cachestate(Some(account_id)).await,
    +                            CacheState::Offline | CacheState::OfflineNextCheck(_)
    +                        ) =>
    +                {
    +                    let mut dbtxn = self.db.write().await;
    +                    self.client
    +                        .unix_user_offline_auth_init(
    +                            account_id,
    +                            token.as_ref(),
    +                            service,
    +                            no_hello_pin,
    +                            &mut dbtxn,
    +                        )
    +                        .await
    +                }
                     Ok(res) => Ok(res),
                     Err(e) => {
                         if force_reauth {
    @@ -4646,7 +4666,7 @@
                 (
                     &mut AuthSession::InProgress {
                         ref account_id,
    -                    service: _,
    +                    ref service,
                         id: _,
                         token: Some(ref token),
                         pending_password: _,
    @@ -4656,7 +4676,7 @@
                         ref mut cred_handler,
                         // Only need in online auth.
                         shutdown_rx: _,
    -                    no_hello_pin: _,
    +                    no_hello_pin,
                         force_reauth,
                     },
                     _,
    @@ -4668,6 +4688,29 @@
                         ));
                     }
     
    +                // The network can go away while the question stands. Such a
    +                // sign-in ends offline only where one may begin offline.
    +                if online_at_init {
    +                    let mut dbtxn = self.db.write().await;
    +                    let offline = self
    +                        .client
    +                        .unix_user_offline_auth_init(
    +                            account_id,
    +                            Some(&**token),
    +                            service,
    +                            no_hello_pin,
    +                            &mut dbtxn,
    +                        )
    +                        .await;
    +                    match offline {
    +                        Ok((AuthRequest::InitDenied { msg }, _)) => {
    +                            return Ok(PamAuthResponse::Denied(msg));
    +                        }
    +                        Ok(_) => {}
    +                        Err(_) => return Err(ResolverError),
    +                    }
    +                }
    +
                     // We are offline, continue. Remember, authsession should have
                     // *everything you need* to proceed here!
                     //
    --- a/src/pam/src/pam/mod.rs
    +++ b/src/pam/src/pam/mod.rs
    @@ -202,15 +202,6 @@ impl MessagePrinter for PamConvMessagePrinter {
         }
     }

    -fn should_capture_keyring_secret(prompt: &str) -> bool {
    -    let prompt = prompt.trim().to_lowercase();
    -    if prompt.contains("confirm") {
    -        return false;
    -    }
    -
    -    prompt.contains("pin") || prompt.contains("password")
    -}
    -
     pub struct KeyringCaptureMessagePrinter {
         inner: Arc<dyn MessagePrinter>,
         captured: Arc<Mutex<Option<String>>>,
    @@ -236,12 +227,14 @@ impl MessagePrinter for KeyringCaptureMessagePrinter {
         }

         fn prompt_echo_off(&self, prompt: &str) -> Option<String> {
    -        let result = self.inner.prompt_echo_off(prompt);
    -        if let Some(ref cred) = result {
    -            if should_capture_keyring_secret(prompt) {
    -                if let Ok(mut captured) = self.captured.lock() {
    -                    *captured = Some(cred.clone());
    -                }
    +        self.inner.prompt_echo_off(prompt)
    +    }
    +
    +    fn prompt_keyring_secret(&self, prompt: &str) -> Option<String> {
    +        let result = self.inner.prompt_keyring_secret(prompt);
    +        if let Some(ref secret) = result {
    +            if let Ok(mut captured) = self.captured.lock() {
    +                *captured = Some(secret.clone());
                 }
             }
             result
    @@ -826,7 +819,7 @@ impl PamHooks for PamKanidm {
                             Ok(assertion) => assertion,
                             Err(e) => {
                                 msg_printer.print_text(&tr_fmt(
    -                                "{code}: {message}\nIf you are now prompted for a password from pam_unix, please disregard the prompt, go back and try again.",
    +                                "{message}",
                                     &[
                                         ("code", format!("{:?}", e)),
                                         ("message", tr("Entra Id Fido authentication failed.")),
  '';

  himmelblau = pkgs.rustPlatform.buildRustPackage {
    pname = "tiaris-himmelblau";
    inherit version src;

    cargoLock = {
      lockFile = "${src}/Cargo.lock";
      # Its one git source.
      outputHashes."rsa-0.10.0" = "sha256-zT41vu/jeCJZIwLOCfAgEepz+XjXgnvSeMASrzVL56E=";
    };

    patches = [ fixes ];

    postPatch = ''
      # The login prompts are translated; the catalogs sit beside the binaries.
      substituteInPlace src/common/src/i18n.rs \
        --replace-fail '"/usr/share/locale"' "\"$out/share/locale\""
    '';

    # Upstream denies every warning, and a newer compiler finds new ones.
    env.RUSTFLAGS = "--cap-lints warn";

    # nixpkgs' Cargo hook asks aws-lc-sys for the system's AWS-LC, whose headers
    # would collide with OpenSSL's. Build the copy inside the crate instead.
    preBuild = "unset AWS_LC_SYS_USE_SYSTEM";

    nativeBuildInputs = [
      pkgs.pkg-config
      pkgs.rustPlatform.bindgenHook
      # src/common/build.rs and src/daemon/build.rs generate the config parser
      # from src/common/docs-xml/himmelblauconf.
      pkgs.python3
      # msgfmt, for the translated login prompts.
      pkgs.gettext
    ];

    buildInputs = [
      pkgs.openssl
      pkgs.dbus
      pkgs.udev
      pkgs.pam
      pkgs.sqlite
    ];

    cargoBuildFlags = [
      "--package" "himmelblaud"
      "--package" "aad-tool"
      "--package" "pam_himmelblau"
      "--package" "nss_himmelblau"
      # Two Kanidm crates name a newer compiler than NixOS 26.05 has, without
      # needing it.
    ] ++ lib.optional (lib.versionOlder pkgs.rustc.version "1.99") "--ignore-rust-version";

    doCheck = false;

    postInstall = ''
      # glibc dlopens libnss_<service>.so.2; cargo emits the unversioned name.
      # Same rename as the authd NSS module.
      ln -s libnss_himmelblau.so $out/lib/libnss_himmelblau.so.2

      # Upstream leaves the PAM module at $out/lib/libpam_himmelblau.so and its
      # own NixOS module references that path, while Debian installs it as
      # pam_himmelblau.so under lib/security. Provide both so either spelling
      # in a PAM stack resolves.
      install -Dm755 $out/lib/libpam_himmelblau.so $out/lib/security/pam_himmelblau.so
      ln -s pam_himmelblau.so $out/lib/security/libpam_himmelblau.so

      while IFS= read -r language; do
        language="$(printf '%s' "''${language%%#*}" | tr -d '[:space:]')"
        [ -n "$language" ] || continue
        catalog="$out/share/locale/$language/LC_MESSAGES/himmelblau.mo"
        mkdir -p "''${catalog%/*}"
        msgfmt --check-format --output-file "$catalog" "po/$language.po"
      done < po/LINGUAS

      install -Dm644 man/man1/aad-tool.1 $out/share/man/man1/aad-tool.1
      install -Dm644 man/man5/himmelblau.conf.5 $out/share/man/man5/himmelblau.conf.5
      install -Dm644 man/man8/himmelblaud.8 $out/share/man/man8/himmelblaud.8
      install -Dm644 man/man8/himmelblaud_tasks.8 $out/share/man/man8/himmelblaud_tasks.8
      install -Dm644 man/man8/pam_himmelblau.8 $out/share/man/man8/pam_himmelblau.8
    '';

    meta = {
      description = "Microsoft Entra ID authentication for Tiaris workstations";
      homepage = "https://github.com/himmelblau-idm/himmelblau";
      license = lib.licenses.gpl3Plus;
      platforms = lib.platforms.linux;
    };
  };
in
{
  inherit himmelblau src version;
}
