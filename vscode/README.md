# POORIA Debugger for VS Code

A thin VS Code extension that launches `pordbg --dap` and speaks the Debug
Adapter Protocol to it. All debugging (breakpoints, conditions, logpoints,
stepping, variables, watch/hover evaluation, `setVariable`, disassembly,
exception breakpoints) is implemented by `pordbg` in this repository —
the extension only finds the binary and spawns it.

## Build pordbg

```sh
cd runtime
make pordbg
```

## Use from this repository (development host)

1. Copy or symlink `vscode/` to `~/.vscode/extensions/pooria-debug-0.1.0`
   (or open `vscode/` and press F5 with the Extension Development Host).
2. Open a folder containing `runtime/pordbg` (or set `PORDBG` in the
   environment, or `"pordbgPath"` in the launch configuration).
3. Open a `.pooria` file, add breakpoints, and press F5 with the
   **Debug POORIA program** configuration:

```json
{
  "type": "pooria",
  "request": "launch",
  "name": "Debug POORIA program",
  "program": "${file}",
  "stopOnEntry": false
}
```

Optional launch attributes:

- `stdin` — file fed to the program's `input()` / `read_line()`.
- `pordbgPath` — explicit path to the `pordbg` binary.

## Sample launch.json

See `vscode/launch.json`.
