// VS Code debug adapter factory for pordbg --dap.
//
// The heavy lifting is all in `pordbg`: VS Code speaks DAP to
// `pordbg --dap` over stdin/stdout, so the extension only resolves the
// binary path and spawns it. A fallback "inline" adapter is NOT used;
// there is no JavaScript interpreter of POORIA.
"use strict";

const vscode = require("vscode");
const path = require("path");
const fs = require("fs");

function isExecutable(p) {
  try {
    fs.accessSync(p, fs.constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

function findPordbg(config) {
  if (config && config.pooriadbgPath && isExecutable(config.pooriadbgPath)) {
    return config.pooriadbgPath;
  }
  const env = process.env.PORDBG;
  if (env && isExecutable(env)) return env;
  const exe = process.platform === "win32" ? "pordbg.exe" : "pordbg";
  const folders = vscode.workspace.workspaceFolders || [];
  for (const f of folders) {
    const root = f.uri.fsPath;
    for (const cand of [
      path.join(root, "runtime", exe),
      path.join(root, "bin", exe),
      path.join(root, exe),
    ]) {
      if (isExecutable(cand)) return cand;
    }
  }
  // fall back to PATH
  return exe;
}

class PooriaDebugAdapterFactory {
  createDebugAdapterDescriptor(session) {
    const config = session.configuration || {};
    const cmd = findPordbg(config);
    return new vscode.DebugAdapterExecutable(cmd, ["--dap"], {
      cwd: vscode.workspace.workspaceFolders
        ? vscode.workspace.workspaceFolders[0].uri.fsPath
        : undefined,
    });
  }
}

function activate(context) {
  context.subscriptions.push(
    vscode.debug.registerDebugAdapterDescriptorFactory(
      "pooria",
      new PooriaDebugAdapterFactory()
    )
  );
  // pordbg launches the program itself from the `program` attribute; VS
  // Code sends launch over DAP, so no separate run/debug provider is needed.
}

function deactivate() {}

module.exports = { activate, deactivate };
