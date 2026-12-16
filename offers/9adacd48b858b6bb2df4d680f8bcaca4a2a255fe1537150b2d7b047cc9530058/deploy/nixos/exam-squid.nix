{ pkgs }:
let
  examSquid = pkgs.squid.overrideAttrs (old: {
    patches = (old.patches or [ ]) ++ [ (pkgs.writeText "exam-connect-denial.patch" ''
      --- a/src/client_side_request.cc
      +++ b/src/client_side_request.cc
      @@ -1302,3 +1302,11 @@
      +    // Exam serves an access denial before establishing a TLS tunnel.
      +    // Preserve http_access's error; never bump solely to deliver it.
      +    if (error && error->httpStatus == Http::scForbidden) {
      +        http->sslBumpNeed(Ssl::bumpEnd);
      +        http->al->ssl.bumpMode = Ssl::bumpEnd;
      +        return false;
      +    }
      +
           if (error) {
               debugs(85, 5, "SslBump applies. Force bump action on error " << errorTypeName(error->type));
               http->sslBumpNeed(Ssl::bumpBump);
    '') ];
  });
in examSquid
