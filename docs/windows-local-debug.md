# Windows local development with lpcprj

This opt-in mode attaches LPC Support and the editor to the same driver as
the game client. It does not start a second driver or copy the mudlib.
Only enable this for a trusted development project. An attached debugger can
read the entire VM and a breakpoint stops all players. Never enable on a
production server. Keep the debug port on loopback.

## One-time setup

Use the installed Windows tools. In a private user-only directory
`%LOCALAPPDATA%\FluffOS\local-debug`, save `settings.json` as UTF-8.
Do not put this directory inside a project, in a synced folder or in source
control. Only one registered debug session is supported at a time.

```json
{
  "config": "D:/mud/config/config.dev",
  "project": "D:/mud",
  "port": 44711,
  "directories": ["checks"],
  "allow": ["compile"],
  "heartbeat": "temp/debug-pulse"
}
```

Use absolute paths and an ASCII runtime path for the current Windows MCP client.
Make the development master implement `valid_debugger(string ip)` for
`127.0.0.1` only. Have the game loop overwrite the heartbeat file with a
strictly increasing decimal number every second. If a separate development master
is required, set the optional `master` key to its absolute LPC object path.
It can inherit the application's master. Preserve its normal initialization.
Set `LPC_MCP_AUTH_FILE` to the absolute path of `grant.json` in the private
directory for trusted clients. Use instance `dev` and the same mudlib root.
Grant `test` and `reload` only if needed. Reload can destroy live objects.

## Operation

Run `lpcprj D:\mud\config\config.dev` as usual. The launcher checks the
source path and mudlib root. It resolves the relative mudlib against the config
directory and writes a private runtime configuration with a fresh debug token.
The original project config stays unchanged. The driver command line shows
the generated file. Other settings, including game ports, are inherited.
The grant records the driver path, PID and Windows creation time.
Wait for startup and heartbeat before attaching. Only one debugger can
control the VM. Disconnect before switching between editor and AI.

`lpccp --compile-only D:\mud\config\config.dev /checks/demo.c` resolves the
active private configuration automatically. Explicit pipe IDs are unchanged.
Normal driver exit removes the grant and runtime file. After forced termination
a stale file can remain. PID and creation time checks prevent its reuse by
LPC Support. Stop any orphaned driver before restarting. Remove settings.json
after shutdown to disable registration. No settings are installed by default.

Run `pwsh -File scripts/test-local-debug.ps1 -InstallImage build/install-image`
to verify project checks, duplicate launches, identity, compilation and cleanup.
