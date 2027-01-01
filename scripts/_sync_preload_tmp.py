from pathlib import Path

rb = Path("runtime/scripts/rgss1_preload.rb").read_bytes()
hpp = Path("runtime/include/pocketxp/compat/rgss1_preload.hpp")
text = hpp.read_text(encoding="utf-8")
start_marker = 'R"PXP_PRELOAD('
end_marker = ')PXP_PRELOAD";'
i = text.index(start_marker) + len(start_marker)
j = text.index(end_marker)
out = text[:i].encode("utf-8") + rb + text[j:].encode("utf-8")
hpp.write_bytes(out)
print(len(rb), len(out))
