# Build on a paired worker

The host builds the frontend locally. The worker receives the resulting assets,
the manifest and the runtime lock, not a shell command or the whole checkout.
For desktop builds, install the verified release runtime in the worker store first. Neither
the worker nor the client needs to download a runtime during the job.

## Provision an endpoint

Use a dedicated account and store for each trusted project. Provision each
side with a P-256 identity: set `TUREEN_WORKER_CERT` to its public certificate
in PEM format and `TUREEN_WORKER_KEY` to its local OpenSSL provider key URI.
Keep private keys on their original machines. Exchange and confirm both SPKI
fingerprints through an authenticated channel. This interface consumes pins;
it does not discover peers or implement first-contact pairing.

To compute the fingerprint from a known certificate:

```sh
openssl x509 -in "$TUREEN_WORKER_CERT" -pubkey -noout |
  openssl pkey -pubin -outform DER | openssl dgst -sha256
```

On the worker, start a single-project grant. The peer argument is the client's
64 lowercase hexadecimal digits. Stop the service to revoke this grant.

```sh
tureen worker serve --peer "$CLIENT_PIN" --project-id dev.example.app
```

By default the worker listens on `127.0.0.1:47101`. For remote access, keep
that default and forward the port over SSH from the build host:

```sh
ssh -N -o ExitOnForwardFailure=yes -L 127.0.0.1:47101:127.0.0.1:47101 "$WORKER_SSH"
```

Both ends still require mutual TLS 1.3. For direct access, a non-loopback
IPv4 address (including `0.0.0.0`) requires **both** `--listen <IPv4>` and
`--allow-non-loopback`. This exposes a listener even between jobs, until
the worker stops. Prefer the tunnel; if direct access is necessary, bind
only the intended interface and restrict inbound traffic.

On the host, create the following endpoint record in the host store under
`workers/wrk_<worker-pin>.json`. The pin is the **worker's** SPKI hash,
not the client's hash or a hash of the certificate. Never change it just
because a connection failed.

```json
{"address":"127.0.0.1","port":"47101"}
```

```sh
tureen build --worker "wrk_$WORKER_PIN" --target linux-x64 --json
```

The client publishes the archive under the normal output name and updates
the lockfile. The JSON result includes the archive BLAKE3 and the number of
uploaded blobs. A store GC can evict source blobs; a later job uploads them
again. Cached files are checked for size and hash before use.

## Signing

To enable signing, start the worker with `--sign-command` naming a trusted
local signing program. The client's only signing option is `--sign`.
The worker prints the pending job ID; run `tureen worker approve <job-id>`
on the worker and confirm the project, target and request digest in a terminal.
Without this confirmation the job times out. The packaging hook signs the
staged executable or bundle before archiving. `signed: true` reports the
configured signer's success, not platform notarization. Verify the platform
signature before deployment.

## Limits and coverage

A worker serves one job at a time, in a private directory with a clean
environment. Input is limited to 4,096 descriptors, 32 MiB per blob and
64 MiB in total; output is limited to 256 MiB. The process group has a
120-second deadline. The worker checks its store budget before accepting
new blobs. It appends job start, signature approval and completion or
failure to `worker-audit.jsonl` in the store. Archive entry names are not
used as extraction paths. This is not a multi-tenant execution sandbox;
never run a signer that executes project code.

The desktop backend uses the same packager as local builds. iOS uses a
separate source-build adapter. Native plugin compilation, discovery, SSH
provisioning and streaming an SBOM are not implemented by this transport.

### macOS platform adapter (UNVERIFIED)

On macOS, `worker serve --ios-builder <absolute-executable>` grants the
project access to an operator-installed iOS build/sign adapter. The client
requests `--target ios-arm64 --sign`. This uses the same per-job approval,
deadlines and limits as desktop signing. Linux workers reject this target.

Tureen executes that fixed program directly, with target and requested
profile as two arguments. Its working directory contains
`project/tureen.json`, optionally `project/tureen.lock`, and `assets.json`.
Each asset maps its logical `entry` to a worker-chosen local `file`. The
adapter must treat these as data, not execute scripts from the manifest.
The [adapter](../../runtime/ci/ios-worker-adapter.sh) copies only indexed
files into a fresh web directory, runs `ios-build.sh iphoneos dev` from
the worker's trusted checkout and writes `output/app.ipa` (one
`Payload/Tureen.app`) and `project/tureen.lock`. It accepts only the empty
or `minimal` profile. An ad-hoc identity is not accepted.

**Mac setup:** the worker clears its environment and sets `HOME` to the
private job directory. Exporting variables before `worker serve` is not
enough. Install a fixed executable launcher **outside** all job directories.
It must keep the job's current directory, set these values from operator
configuration and directly execute the adapter. Never source an uploaded
file or put a job directory on `PATH`. For example, the launcher's body can be:

```sh
#!/bin/sh
set -eu
. /etc/tureen/ios-worker.conf
export BUNDLE_ID SIGN_IDENTITY PROVISIONING_PROFILE SIGN_ENTITLEMENTS
export IOS_RUNTIME_VERSION IOS_RUNTIME_MANIFEST_BLAKE3
export DEV_PORT
exec "$TRUSTED_CHECKOUT/runtime/ci/ios-worker-adapter.sh" "$@"
```

Only the operator may write the launcher, configuration and source tree.
Use the granted project ID as `BUNDLE_ID`; use an authorized development
identity and absolute paths to matching entitlements and provisioning
profile. The signing account must have access to its signing keychain even
with the job's isolated home. No private key is uploaded. Configure a trusted
Python 3 and the selected Xcode tools on the Mac. Allow time for approval
**and** compilation within the worker's existing 120-second deadline.

Provision the pinned source tree together with its runtime version and the
BLAKE3 of its verified runtime manifest. These values describe the worker
runtime, **not** the app version, app manifest or IPA. The adapter does not
fetch an iOS release or authenticate the source checkout. It preserves
other targets and refuses a conflicting iOS pin. The lock entry uses
`runtime/ios-arm64/minimal/release` as required by the current worker
protocol; the actual app uses the development executable and signature.

### Linux-initiated physical device check (UNVERIFIED)

There are three distinct paths; forwarding the worker port supplies only
the first:

1. **Linux CLI → Mac worker:** pinned mutual TLS over the provisioned endpoint.
   On the Mac, start the worker with `--peer "$CLIENT_PIN" --project-id "$BUNDLE_ID"
   --ios-builder "$LOCAL_LAUNCHER"`. Confirm the pending job with
   `tureen worker approve <job-id>` on a Mac terminal.
2. **Linux → Mac → iPhone:** provision a known-hosts-pinned SSH config alias
   for a Mac with Xcode's `devicectl` and the explicitly selected, trusted
   developer-mode phone. Install [ios-device-check.sh](../../runtime/ci/ios-device-check.sh)
   there as `tureen-ios-device-check` on the noninteractive SSH path. Linux
   checks the signed build response and recomputes the returned IPA's BLAKE3.
   It streams those bytes, not a worker-side pathname. The Mac checks the
   transfer SHA-256, device platform, dev origin, bundle ID and Apple code
   signature against the expected team before installing and launching
   ([Apple code signing requirements](https://developer.apple.com/documentation/technotes/tn3127-inside-code-signing-requirements)).
3. **iPhone loopback → Linux fixture:** supply an authorized device tunnel
   from the selected phone's `localhost:$DEV_PORT` to Linux
   `127.0.0.1:$DEV_PORT` (default 5173). It must preserve the HTTP Host
   header. No tunnel is discovered or created by the check. Do not expose the
   fixture server on the LAN. Only this test should use the forwarded port.

On Linux, configure `WORKER_ID` (the pinned `wrk_…`), `MAC_SSH_ALIAS`,
`DEVICE_ID`, `TEAM_ID`, `BUNDLE_ID` and, if needed, `DEV_PORT` to match
the Mac. The script needs the worker-enabled CLI, `b3sum`, Python 3, SSH and
GNU coreutils. Run from the checkout:

```sh
runtime/ci/ios-device-check.sh > device-result.json
```

The probe serves [check.js](../../runtime/tests/ios/web/check.js) from the
fixture directory. A fresh URL embedded in the build ties its result to
this launch. The page must fetch the expected asset and receive
`E_UNSUPPORTED` from the native bridge. A launch alone, an old result,
a failed check or a timeout cannot produce a success report. Use only the
JSON on stdout from a successful run as evidence; do not publish the IPA
(it embeds provisioning data) or raw worker or device logs. The check
does not measure device listeners or HMR.

**VERIFIED on Linux:** [7 contract tests and 4,096 path cases](../../runtime/results/ios/linux-worker-contract.txt)
and [2 portable C++ test suites](../../runtime/results/ios/linux-host.txt).
[Physical device](../../runtime/results/ios/linux-macos-device.json):
**UNVERIFIED**. Linux stand-ins are not Apple signing or installation evidence.
