# HTTP Cookie session acceptance

The final WM6 ARMV4I Debug and Release runs each passed
`1255,1342,1350,1390,999` with five observed OK results, complete logs,
matching Core paths and no new crash dumps.

- Debug evidence: `tmp/device-runs/20261209-233613-cookie-debug-accepted`
- Release evidence: `tmp/device-runs/20261209-233700-cookie-release-accepted`

TEST1390 exercises the public HTTP jar and Browser adapter. Policy cases cover
host/domain/path, public-suffix rejection, Secure and HttpOnly, SameSite,
prefix rules, Max-Age precedence, pre-1970 expiry, deletion, empty values,
capacity without partial output, separate profiles and two worker threads.
A device loopback server observes POST login, two Set-Cookie fields, 303 GET,
the protected request, script-side HttpOnly exclusion and rejected overwrite,
shared script mutation, a separate unauthenticated jar, logout and the
subsequent 401. Callback reentry and unregister fallback are checked.

All 32 previous HTTP and 258 Browser declarations and their prior public
structure fields were preserved. The final ARMV4I DLLs export all 39 HTTP
and 260 Browser declarations. The builds used the shared workspace, including
pre-existing edits in other components. Those edits remain outside this batch.

## Failed candidates and recovery

The first network fixture omitted Winsock initialization. Subsequent runs
exposed two native stack-overflow exceptions (0xC00000FD). Dumps were recovered
to `tmp/cookie-crash-evidence/`. Nested 8 KiB temporary arrays were removed,
selection now checks capacity before writing, and temporary header/bridge
buffers use bounded heap allocations. A later fixture needed HTTP module
initialization, and the Browser's new fields needed explicit initialization.
The final runs contain no new exception.

VS2008 repeatedly crashed in msenv.dll or an unknown module with access
violation during parallel builds. A formal clean rebuild also encountered
this host failure. Final builds used the normal solution entry with project
concurrency temporarily set to one. The same script restored the original
ConcurrentBuilds value of eight in finally after each attempt. Only identified
crashed command-line build processes and their compiler were cleaned up.

An external-card deployment failed creating fonts with device error 183.
The gate's storage preflight admitted internal Temp, where both accepted
runs deployed. Complete logs were retrieved before gate cleanup.

## Remaining acceptance

These gates establish plaintext HTTP session integration and secure-cookie
policy. They do not establish a controlled successful HTTPS login,
full registrable-domain SameSite, a shipped public-suffix snapshot, disk
persistence, or positron.exe consumer integration. The next consumer gate
must share one jar across navigation, subresources and document.cookie.
Stable calling rules are in [HTTP_COOKIES.md](../HTTP_COOKIES.md).
