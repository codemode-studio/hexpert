import json
from pathlib import Path
import re
import sys
import textwrap


def read_presets(swift):
    declared = re.search(r"static let all = \[([^]]+)\]", swift)
    if not declared:
        raise ValueError("Missing InstructionPreset.all")
    names = [name.strip() for name in declared[1].split(",") if name.strip()]
    presets = {}
    for key, body in re.findall(r'static let (\w+) = InstructionPreset\((.*?)\n    \)', swift, re.S):
        fields = dict(re.findall(r'^\s*(id|name|summary): (".*"),$', body, re.M))
        item = {field: json.loads(fields[field]) for field in ("id", "name", "summary")}
        guide = re.search(r'instructions: """\n(.*?)\n +"""', body, re.S)
        if not guide:
            raise ValueError(f"Missing instructions for {key}")
        lines = textwrap.dedent(guide[1]).replace("\\\n", "")
        if not lines.strip() or "\\" in lines:
            raise ValueError(f"Empty or unsupported instructions for {key}")
        presets[key] = {**item, "instructions": lines}
    items = [presets[key] for key in names]
    if not items or len({item["id"] for item in items}) != len(items):
        raise ValueError("Missing or duplicate meeting presets")
    return items


if __name__ == "__main__":
    source, header = map(Path, sys.argv[1:])
    data = json.dumps(read_presets(source.read_text(encoding="utf-8")), ensure_ascii=False)
    header.write_text(f'constexpr auto meetingPresets = R"presets({data})presets";\n', encoding="utf-8")
