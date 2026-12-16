"""Turn compiled SPIR-V into endian-independent, aligned C++ words."""
import pathlib, struct, sys
source, header, name = sys.argv[1:]
words = [f"0x{x:08x}u" for x, in struct.iter_unpack("<I", pathlib.Path(source).read_bytes())]
assert words[0] == "0x07230203u"
with open(header, 'w', encoding='ascii') as out:
    print('#pragma once\n#include <cstdint>\nnamespace vera::spv {', file=out)
    print('inline constexpr std::uint32_t', name, '[] = {', file=out)
    for i in range(0, len(words), 8):
        print(','.join(words[i:i+8])+',', file=out)
    print('};\n}', file=out)
