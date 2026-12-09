"""Read compiled Starfield Papyrus (.pex) far enough to list every static call.

Only reads; never runs consumer code. Format reference:
https://github.com/Orvid/Champollion/blob/main/Pex/FileReader.cpp (Starfield: game id 4,
guards, and the variadic LOCK/UNLOCK/TRY_LOCK_GUARDS opcodes).
"""
import struct
from dataclasses import dataclass, field
from pathlib import Path

# opcode -> (fixed argument count, variadic)
OPCODES = {
    0x00: (0, False), 0x01: (3, False), 0x02: (3, False), 0x03: (3, False), 0x04: (3, False),
    0x05: (3, False), 0x06: (3, False), 0x07: (3, False), 0x08: (3, False), 0x09: (3, False),
    0x0A: (2, False), 0x0B: (2, False), 0x0C: (2, False), 0x0D: (2, False), 0x0E: (2, False),
    0x0F: (3, False), 0x10: (3, False), 0x11: (3, False), 0x12: (3, False), 0x13: (3, False),
    0x14: (1, False), 0x15: (2, False), 0x16: (2, False),
    0x17: (3, True),   # callmethod name, self, result, args...
    0x18: (2, True),   # callparent name, result, args...
    0x19: (3, True),   # callstatic object, name, result, args...
    0x1A: (1, False), 0x1B: (3, False), 0x1C: (3, False), 0x1D: (3, False),
    0x1E: (2, False), 0x1F: (2, False), 0x20: (3, False), 0x21: (3, False),
    0x22: (4, False), 0x23: (4, False), 0x24: (3, False),
    0x25: (1, False), 0x26: (3, False), 0x27: (3, False), 0x28: (5, False), 0x29: (5, False),
    0x2A: (3, False), 0x2B: (3, False), 0x2C: (1, False), 0x2D: (3, False), 0x2E: (1, False),
    0x2F: (6, False),
    0x30: (0, True), 0x31: (0, True), 0x32: (1, True),  # Starfield guard opcodes
}
CALLSTATIC, CALLMETHOD = 0x19, 0x17


class PexError(ValueError):
    pass


@dataclass
class Call:
    script: str        # object the call targets (callstatic) or '' (callmethod)
    function: str
    args: list         # [(kind, value)]; kind in identifier/string/int/float/bool/none
    caller: str        # "<object>.<state>.<function>"


@dataclass
class Script:
    name: str
    parent: str
    functions: dict = field(default_factory=dict)  # lower name -> (return, [(name, type)], native, global)
    calls: list = field(default_factory=list)


class _Reader:
    def __init__(self, data):
        self.data, self.pos = data, 0

    def num(self, fmt):
        try:
            value = struct.unpack_from('<' + fmt, self.data, self.pos)[0]
        except struct.error as error:
            raise PexError('truncated PEX') from error
        self.pos += struct.calcsize(fmt)
        return value

    def skip(self, count):
        self.pos += count
        if self.pos > len(self.data):
            raise PexError('truncated PEX')

    def text(self):
        size = self.num('H')
        start = self.pos
        self.skip(size)
        return self.data[start:self.pos].decode('utf-8', 'replace')

    def name(self):
        index = self.num('H')
        if index >= len(self.strings):
            raise PexError(f'string index {index} out of range')
        return self.strings[index]

    def value(self):
        kind = self.num('B')
        if kind == 0:
            return ('none', None)
        if kind == 1:
            return ('identifier', self.name())
        if kind == 2:
            return ('string', self.name())
        if kind == 3:
            return ('int', self.num('i'))
        if kind == 4:
            return ('float', self.num('f'))
        if kind == 5:
            return ('bool', bool(self.num('B')))
        raise PexError(f'unknown value type {kind} at {self.pos - 1}')


def read(path):
    """Return a list of Script objects for one .pex file."""
    r = _Reader(Path(path).read_bytes())
    if r.num('I') != 0xFA57C0DE:
        raise PexError('invalid PEX magic')
    if r.num('B') != 3:
        raise PexError('unsupported PEX major')
    r.num('B')
    if r.num('H') != 4:
        raise PexError('PEX is not Starfield')
    r.skip(8)
    r.text(); r.text(); r.text()
    r.strings = [r.text() for _ in range(r.num('H'))]
    if r.num('B'):
        r.skip(8)
        for _ in range(r.num('H')):
            r.skip(7)
            r.skip(2 * r.num('H'))
        for _ in range(r.num('H')):
            r.skip(10)
            r.skip(2 * r.num('H'))
        for _ in range(r.num('H')):
            r.skip(4)
            r.skip(2 * r.num('H'))
    r.skip(3 * r.num('H'))  # user flag definitions

    def function(owner, label, script):
        result = r.name(); r.name(); r.skip(4)
        flags = r.num('B')
        params = [(r.name(), r.name()) for _ in range(r.num('H'))]
        for _ in range(r.num('H')):
            r.name(); r.name()
        for _ in range(r.num('H')):
            opcode = r.num('B')
            if opcode not in OPCODES:
                raise PexError(f'unknown opcode {opcode:#x} in {label}')
            fixed, variadic = OPCODES[opcode]
            args = [r.value() for _ in range(fixed)]
            extra = []
            if variadic:
                kind, count = r.value()
                if kind != 'int':
                    raise PexError(f'bad variadic count in {label}')
                extra = [r.value() for _ in range(count)]
            if opcode == CALLSTATIC:
                script.calls.append(Call(args[0][1], args[1][1], extra, label))
            elif opcode == CALLMETHOD:
                script.calls.append(Call('', args[0][1], extra, label))
        return result, params, bool(flags & 2), bool(flags & 1)

    scripts = []
    for _ in range(r.num('H')):
        name = r.name()
        r.skip(4)
        script = Script(name, r.name())
        r.name(); r.skip(5); r.name()
        for _ in range(r.num('H')):  # structs
            r.name()
            for _ in range(r.num('H')):
                r.name(); r.name(); r.skip(4); r.value(); r.skip(1); r.name()
        for _ in range(r.num('H')):  # variables
            r.name(); r.name(); r.skip(4); r.value(); r.skip(1)
        for _ in range(r.num('H')):  # guards
            r.name()
        for _ in range(r.num('H')):  # properties
            prop = r.name(); r.name(); r.name(); r.skip(4)
            flags = r.num('B')
            if flags & 4:
                r.name()
            else:
                if flags & 1:
                    function(name, f'{name}.{prop}.get', script)
                if flags & 2:
                    function(name, f'{name}.{prop}.set', script)
        for _ in range(r.num('H')):  # states
            state = r.name()
            for _ in range(r.num('H')):
                fn = r.name()
                signature = function(name, f'{name}.{state or "<default>"}.{fn}', script)
                if not state:
                    script.functions[fn.lower()] = signature
        scripts.append(script)
    if r.pos != len(r.data):
        raise PexError('unparsed PEX bytes')
    return scripts
