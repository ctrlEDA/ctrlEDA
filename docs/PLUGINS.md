# Plugins

A plugin is a program of your own that works with the board open in ctrlEDA and its schematic. It can be written in anything that runs from
the command line (Python, Node.js, PowerShell, a compiled program). It talks to the board through **MCP**, the same tools
that AI agents and `ctrleda-cli mcp` use. What a plugin changes is seen on the board at once and can be undone (Ctrl+Z).

Plugins are managed in **Tools → Plugins → Plugin Manager…**. Installed plugins are in the same menu and start with one
click. What they print (standard error) is shown in the manager window.

## What a plugin is

A folder with the file `plugin.json` and the files of the program:

```json
{
  "id": "board-stamp",
  "name": "Board Stamp",
  "description": "Writes the name of the board and today's date on the silkscreen.",
  "version": "1.0",
  "author": "Name",
  "works_on": "board",
  "command": ["python3", "stamp.py"],
  "command_windows": ["python", "stamp.py"]
}
```

- `id` – letters, digits, dots, hyphens and underscores; also the name of the folder once installed.
- `command` – the program and its arguments (an array or one string). A word that is the name of a file of the plugin
  (`stamp.py`, `bin/tool`) becomes its full path; the others (`python3`, `node`) are looked for in PATH.
- `command_windows`, `command_macos`, `command_linux` – the command for that system, if it differs.
- `works_on` – `board` or `schematic`: that page is shown when the plugin starts. Left out: both, the page stays as it is.
- `needs` – the oldest version of ctrlEDA the plugin works with, such as `0.9.0`; an older one does not start it.
- A plugin runs in its own folder, with the environment variables `CTRLEDA_PLUGIN` (id) and `CTRLEDA_PLUGIN_FOLDER`
  (folder).

## How a plugin talks to the board

It writes one JSON-RPC 2.0 request per line to **standard output** and gets one answer per line on **standard input**:
first `initialize`, then `tools/list` (the list of tools with descriptions) and `tools/call`. What the user should see goes
to **standard error**. When the plugin ends, the window shows its exit code.

```python
import json, sys

def call(i, method, params):
    sys.stdout.write(json.dumps({"jsonrpc": "2.0", "id": i, "method": method, "params": params}) + "\n")
    sys.stdout.flush()
    return json.loads(sys.stdin.readline())

call(1, "initialize", {})
info = call(2, "tools/call", {"name": "board_info", "arguments": {}})
print(info["result"]["content"][0]["text"][:200], file=sys.stderr)
```

## The schematic and what is selected

- The tools whose names begin with `sch_` work on one sheet: when the plugin starts, the one open in the window.
  `sch_sheet_enter` goes to another, `sch_info` lists the parts, wires, labels, tables and nets of the sheet.
- `selection_get` tells the page that is shown, the open sheet, the references of the selected parts (`parts`) and the
  other things selected (`others`: wires, tracks, vias...). Without a window (`ctrleda-cli mcp`) `window` is false.

Whole examples: [plugins/board-stamp](../plugins/board-stamp) for the board, [plugins/part-list](../plugins/part-list) for the
schematic. A plugin can be tried without the
window too: `ctrleda-cli mcp` has the same on its input and output.

## Installing and safety

- The tab **Catalogue** shows the plugins of the list [plugins/index.json](../plugins/index.json) of this repository.
  **Install or Update** fetches the ZIP of a plugin, compares its size and SHA-256 with the list and installs it. When they
  differ, or another plugin is inside, nothing is installed.
- **Install from a ZIP…** installs an archive with `plugin.json` at its top or in its one folder (as GitHub packs a
  repository). An archive with names that lead out of its folder is refused.
- **Install from a Folder…** copies the folder of the plugin into the folder of plugins (Open the Plugins Folder). A newer
  version replaces the older one.
- A plugin is a program that runs with your rights. ctrlEDA asks before it starts for the first time; "do not ask again for
  this version" holds until `plugin.json` changes or the plugin is installed again.
- A checksum says that a file is the one of the list, not that its program is harmless.
- The environment variable `CTRLEDA_PLUGINS` names another folder of plugins, `CTRLEDA_PLUGIN_INDEX` another catalogue (an
  https address or a file).

## A plugin into the catalogue

Open a pull request on this repository. Either way the plugin needs `license` and `author`, and may have `homepage`
(https) and `systems` (`["windows", "macos", "linux"]`, left out: all).

- **Kept here:** put its folder, called as its `id`, into `plugins/` and run `python3 tools/plugins.py build`. It packs the
  ZIP and writes the list. Every change needs a new `version`.
- **Kept elsewhere:** add an entry to `plugins/elsewhere.json` with the keys of `plugins/index.json`: the https address of
  the ZIP of one version (`url`), its `size` in bytes and `sha256`. Run the same command.

`python3 tools/plugins.py check` says what does not fit; it runs for every pull request.
