"""Part List on the Sheet: a plugin for the schematic of ctrlEDA.

It asks what is selected in the window (selection_get), reads the open sheet (sch_info) and puts a table of
the parts on it (sch_table). A table it made before is changed, not made twice. What it does can be undone.
"""
import json
import re
import sys

HEADER = ["Qty", "Value", "Footprint", "References"]
_next_id = 0


def call(method, params=None):
    global _next_id
    _next_id += 1
    sys.stdout.write(json.dumps({"jsonrpc": "2.0", "id": _next_id, "method": method, "params": params or {}}) + "\n")
    sys.stdout.flush()
    answer = json.loads(sys.stdin.readline())
    if "error" in answer:
        raise RuntimeError(answer["error"].get("message", "error"))
    return answer["result"]


def tool(name, **arguments):
    result = call("tools/call", {"name": name, "arguments": arguments})
    text = result["content"][0]["text"]
    if result.get("isError"):
        raise RuntimeError(text)
    return json.loads(text)


def natural(reference):
    return [int(piece) if piece.isdigit() else piece for piece in re.split(r"(\d+)", reference)]


def rows_of(parts):
    """One row for each value and footprint, the references in their order."""
    groups = {}
    for part in parts:
        groups.setdefault((part["value"], part["footprint"]), set()).add(part["reference"])
    rows = [[str(len(names)), value, footprint, ", ".join(sorted(names, key=natural))] for (value, footprint), names in groups.items()]
    return sorted(rows, key=lambda row: natural(row[3]))


def main():
    call("initialize", {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "part-list", "version": "1.0"}})
    chosen = tool("selection_get")
    if chosen["window"]:
        tool("sch_sheet_enter", sheet=chosen["sheet"])
    sheet = tool("sch_info")
    # Symbols of supplies have no footprint and are no parts.
    parts = [part for part in sheet["parts"] if part["footprint"]]
    if chosen["page"] == "schematic" and chosen["parts"]:
        parts = [part for part in parts if part["reference"] in chosen["parts"]]
    if not parts:
        print("There are no parts with a footprint to list.", file=sys.stderr)
        return
    cells = [HEADER] + rows_of(parts)
    for index, table in enumerate(sheet["tables"]):
        if table["cells"] and table["cells"][0] == HEADER:
            tool("sch_table", index=index, cells=cells)
            print("The table is up to date: %d rows." % (len(cells) - 1), file=sys.stderr)
            return
    # To the right of everything drawn, level with its top.
    places = [pin["at"] for part in sheet["parts"] for pin in part["pins"]] + [part["at"] for part in sheet["parts"]]
    places += [wire[end] for wire in sheet["wires"] for end in ("from", "to")]
    tool("sch_table", cells=cells, x=max(place[0] for place in places) + 12.7, y=max(place[1] for place in places))
    print("A table of %d rows is on the sheet." % (len(cells) - 1), file=sys.stderr)


if __name__ == "__main__":
    try:
        main()
    except Exception as error:  # the window shows what went wrong
        print("Part List: %s" % error, file=sys.stderr)
        sys.exit(1)
