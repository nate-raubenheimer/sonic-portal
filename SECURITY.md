# Security policy

## Report a vulnerability privately

Report a vulnerability through GitHub's private vulnerability reporting. Open the repository's **Security** tab and choose **Report a vulnerability**, or go to <https://github.com/nate-raubenheimer/sonic-portal/security/advisories/new>. Only the maintainers can read the report.

Do not open a public issue, pull request, or discussion for a vulnerability.

Include:

- The commit you tested (`git rev-parse --short HEAD`).
- Your OS, and for a plug-in issue the DAW and the plug-in format.
- The steps or a script that shows the problem, and what an attacker gains.

The maintainers aim to acknowledge a report within 7 days and to agree a disclosure date with you. Sonic Portal is a research project with no paid support, so there is no guaranteed fix time.

## Supported versions

Sonic Portal has no release yet. Only the `main` branch receives fixes.

## Attack surface

The parts that accept input from outside the plug-in process:

- **The hub's listener.** The hub binds `127.0.0.1` on the first free port from 47900 to 47909. The same port serves MCP over HTTP (`POST /mcp`) and the track protocol (JSON lines over TCP). Today the listener runs in `sp-hubd`, a test tool. With P34 it runs inside the SP Master plug-in, in the DAW's process.
- **The install token.** Every MCP request needs `Authorization: Bearer <token>`, and every track sends the token in `hello`. The token is 32 random bytes, hex encoded, in a file only the user can read (mode 0600): `~/Library/Caches/SonicPortal/token` on macOS, and `$XDG_CONFIG_HOME/sonic-portal/token` on Linux. Without the token, a local process gets HTTP 401 or a `bad_token` reject.
- **HTTP origin checks.** The hub answers 403 to a request whose `Host` or `Origin` is not a loopback address. This blocks a web page in a browser from calling the endpoint.
- **Discovery records.** Each hub writes `<dir>/hubs/<instance>.json`. A record holds the port and the MCP URL, never the token.
- **Input parsing.** The hub parses JSON from tracks and MCP clients, up to 4 MiB per line. A connection whose send backlog passes 1 MiB is dropped.

What the design does not defend against:

- A process that runs as the same user can read the token file, and so can drive the mix. The token stops other local users and browser pages, not malware running as you.
- The agent itself. An agent with the token can make any move the guardrails allow. The guardrails limit how far and how often a control moves. They are a safety feature for the mix, not an access control.

The full reasoning is in [architecture section 5](docs/architecture/README.md#5-discovery-auth-and-the-stdio-bridge).

## In scope

- Reaching the listener from another machine or from a browser page.
- Calling MCP tools or connecting as a track without the token.
- Reading the token through the hub, a discovery record, or a log.
- Crashing or hanging the hub or a plug-in with crafted input, because a plug-in crash can take the DAW down with it.
- A move that gets past the guardrail limits.
