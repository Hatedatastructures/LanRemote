# Hub v2 client contract

Use TLS ALPN **lanremote-hub/2** on the configured Hub TCP port. Verify the service certificate pin. Every connection, including an anonymous one, proves possession of its own valid TLS device certificate. A fingerprint is the lowercase SHA-256 of the DER leaf. Keep using the independent end-to-end TLS handshake inside an approved tunnel and pin its peer to the expected fingerprint. An invitation must include the service endpoint, Hub pin, receiver certificate fingerprint and offer secret.

Frames use a big-endian unsigned 16-bit length followed by 1–384 printable ASCII bytes. Separate fields by one space. Open a new TLS stream per command. A listener stays framed and an approved route switches to bytes after its OK frame. Existing v1 and stun.turn listeners keep their wire formats and policies.

| Command | Reply and meaning |
|---|---|
| LOGIN username passwordHex | AUTH access refresh accessTtlSec refreshTtlSec |
| REGISTER invite username passwordHex | Same AUTH. Create an account using a single-use operator invite. |
| REFRESH refresh | Same AUTH. Rotate both tokens atomically, using the same TLS identity. |
| REFRESH-RETRY refresh | Rotate both tokens atomically. For five minutes the same TLS device can recover the same reply by retrying the previous token while those credentials remain current. AUTH gives their remaining lifetimes. |
| LOGOUT access | OK. Revoke the login. |
| BIND access labelHex | OK. Bind or rename the current certificate within this account. |
| UNBIND access fingerprint | OK. Remove an owned device and invalidate its account sessions. |
| DIR access | Zero or more DEVICE fingerprint labelHex online\|offline frames, then END. Presence refers to the account listener. |
| LISTEN access | READY. Remain connected for same-account requests. |
| DIAL access targetFingerprint | Wait for the target receiver to approve and join. Both devices must be bound to the same account. |
| RECEIVE admission [fixedSecret] | OFFER offerSecret ttlSec. Keep this socket open. Use a single-use operator guest invite in invite mode or a single hyphen in explicitly open mode. An optional client-generated fixed secret retains requests on the same listener, with approval for each route. |
| REQUEST offerSecret hostFingerprint | Wait for a live receiver to approve and join. Both parties can be anonymous. The receiver fingerprint must match the identity associated with the offer. |
| JOIN ticket | On approval, each route endpoint receives OK ticket peerFingerprint, then raw duplex bytes. The joining certificate must match the receiver. |
| CREDS ticket | On a separate v2 connection, either member of an active approved route receives TURN expiry:relayId password. Use these values verbatim with TURN UDP or the existing pinned stun.turn TLS port. relayId is an opaque 64-hex TURN-only principal. The password is base64 HMAC-SHA1 over the entire username. |
| FILE ticket | The controller of an active account route can ask for one extra associated stream. The host receives FILE parentTicket fileTicket callerFingerprint. |
| JOINFILE fileTicket | The host of the live parent route joins the file route. Both endpoints receive OK fileTicket peerFingerprint and authenticate the independent nested TLS stream. |

The listener receives IN ticket callerFingerprint support or IN ticket callerFingerprint account. Display and require fresh local approval for each new route. Send APPROVE ticket on that same listener and wait for APPROVED ticket before opening JOIN. Send SKIP ticket to decline and expect SKIPPED ticket. A stale decision yields ERR denied on the listener. Listener heartbeat PING expects PONG. A client PING receives PONG. Closing the listener revokes its pending and active routes, including file routes. A temporary offer can authorize one approval. Stop and start receiving again to create a new offer. Each fixed-key request requires its own local approval. Both endpoints may renegotiate media inside their existing authenticated control connection and wait for the host's restart acknowledgement.

Account names contain 3–64 lowercase ASCII characters, starting with a letter or digit and using letters, digits, period, underscore or hyphen thereafter. Encode passwords (12–96 UTF-8 bytes) and nonempty display labels (up to 48 UTF-8 bytes) as hex. Tokens, invites, offers, tickets and fingerprints are 64 lowercase hex characters. Login and refresh tokens bind to the actual TLS certificate. Commands use ERR protocol, ERR denied, ERR offline, ERR busy, ERR quota or ERR timeout for failure. One-shot command connections close after their final frame.

The route ticket authorizes TURN issuance only after both routes joined and while the route stays open. Clients may renew on that same live authorization. A v2 relay ID is independent of v1 device admission. Each TURN service still enforces its authentication, allocation and bandwidth policies. A previously issued credential has a bounded remaining lifetime. After disconnect, the Hub stops issuing credentials for the ticket.

To discover the TURN UDP port, offer `lanremote-hub/2+turn-port` and `lanremote-hub/2` on the connection that sends `CREDS ticket`. When the extended ALPN is selected, expect `TURN expiry:relayId password udpPort`. `udpPort` is the configured public UDP port or `0` when the service configuration has no port declaration. Apply certificate pinning and credential validation to either ALPN. For v1, use `lanremote-hub/1+turn-port` with `lanremote-hub/1` and send the existing `CREDS` command. Legacy ALPN selections continue to return three fields.

## Numeric pairing on the v1 device listener

Both devices must be admitted to the same pinned Hub. Keep the receiver's existing `LISTEN` connection open. Publish, cancel, and redeem on fresh v1 TLS streams. Durations are whole seconds.

| Command | Reply and meaning |
|---|---|
| `PAIR-OFFER token ttlSec` | `PAIR-CODE digits ttlSec`. Publishes a receiver-owned 64-hex one-time token and an eight-digit code for up to 120 seconds. |
| `PAIR-CANCEL token` | `OK`. Retires the receiver's offer and a pending redeem route. |
| `PAIR-REDEEM digits` | A valid code consumes its lookup and delivers `IN ticket callerFingerprint pair-code` to the receiver. The receiver certificate must match the offer owner when it sends `JOIN ticket`. |

On a successful join, the caller receives `OK receiverFingerprint token` followed by raw tunnel bytes. Authenticate the nested TLS peers to the expected fingerprints. The receiver checks its one-time token and requires local approval before persisting the pair. Limits on redeem attempts apply per certificate, per address, and across the Hub. Existing `LR2` clients continue using `DIAL fingerprint pair`.
