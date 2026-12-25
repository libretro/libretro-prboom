#!/usr/bin/env python3
"""gen_air.py: one of the hardware renderers' shaders as AIR, for Metal.

   OPT=<opt of LLVM 3.5> gen_air.py <name> <source> <in.spv> <out.h>

compile.sh runs it. There is no Metal source: the shader's SPIR-V is
translated to AIR, the Apple Intermediate Representation, which is LLVM IR
with functions and metadata of Apple's, and that is put in the .metallib
container Metal loads. It is the AIR of Metal 1.1, for macOS 10.11, iOS 9
and tvOS 9 and later; a system takes the AIR of every one before it. The
header has the library twice, for iOS and tvOS and for macOS.

OPT names the opt of LLVM 3.5: Apple's bitcode was of that age then, and
what a later LLVM writes such a system cannot read. From
https://github.com/llvm/llvm-project, tag llvmorg-3.5.2, with a compiler
of today:

   cmake llvm -DCMAKE_BUILD_TYPE=Release -DLLVM_TARGETS_TO_BUILD= \\
      -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \\
      -DCMAKE_CXX_FLAGS="-std=c++11 -w -fpermissive -include cstdint" \\
      -DCMAKE_CXX_FLAGS_RELEASE="-O0 -DNDEBUG"
   make opt

Not optimized: GCC 13 and clang 18 make of that source at -O2 an opt that
no longer folds constants (60.5 - 1280.0 stays an expression), and
main() below refuses one that does not.

The SPIR-V has to be one function (spirv-opt
--inline-entry-points-exhaustive). KEEP=<dir> keeps the IR and the
libraries there, to read.

Where the shader's resources go in src/hw/hw_metal.c: the uniform block is
buffer 1 of a vertex function, beside the vertices in buffer 0, and buffer
0 of a fragment function; a texture and its sampler have the number of
their binding.
"""

import hashlib
import os
import re
import struct
import subprocess
import sys

# Name, triple, SDK version and the container's platform. Apple's compiler
# makes tvOS 9 the same as iOS 9.
TARGETS = (
    ("ios",   "air64-apple-ios9.0.0",      (14, 2), 0x0001),
    ("macos", "air64-apple-macosx10.11.0", (11, 1), 0x8001),
)

BUFFER_INDEX = {"vertex": 1, "fragment": 0}

LAYOUT = ("e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64"
          "-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64"
          "-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256"
          "-v512:512:512-v1024:1024:1024-n8:16:32")

FUNCTION_ATTRS = (
    '"correctly-rounded-divide-sqrt-fp-math"="false" '
    '"disable-tail-calls"="false" "less-precise-fpmad"="false" '
    '"no-infs-fp-math"="true" "no-jump-tables"="false" '
    '"no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" '
    '"no-trapping-math"="true" "stack-protector-buffer-size"="8" '
    '"unsafe-fp-math"="true" "use-soft-float"="false"')

TEXTURE = "%struct._texture_2d_t addrspace(1)*"
SAMPLER = "%struct._sampler_t addrspace(2)*"
# texture, sampler, where, whether an offset follows, the offset, whether
# the last is a level and not a bias, the level or the bias
SAMPLE  = ("<4 x float> @air.sample_texture_2d.v4f32(%s nocapture readonly%s, "
           "%s nocapture readonly%s, <2 x float>%s, i1%s, <2 x i32>%s, i1%s, "
           "float%s)")
READ    = ("<4 x float> @air.read_texture_2d.v4f32(%s nocapture readonly%s, "
           "<2 x i32>%s, i32%s)")


def fail(why):
    sys.exit("gen_air.py: " + why)


def floatstr(value):
    return "0x%016X" % struct.unpack("<Q", struct.pack("<d", value))


# ---- SPIR-V, as much of it as the shaders have ---------------------------

class Type:
    def __init__(self, kind, elem=None, count=0, members=()):
        self.kind    = kind      # void bool int float vector matrix array struct ...
        self.elem    = elem
        self.count   = count     # a struct's is its id
        self.members = members

    def ir(self):
        if self.kind == "float":
            return "float"
        if self.kind == "int":
            return "i32"
        if self.kind == "bool":
            return "i1"
        if self.kind == "vector":
            return "<%d x %s>" % (self.count, self.elem.ir())
        if self.kind in ("matrix", "array"):
            return "[%d x %s]" % (self.count, self.elem.ir())
        if self.kind == "struct":
            return "%%b%d" % self.count
        fail("no type for " + self.kind)

    def msl(self):
        if self.kind == "vector":
            return self.elem.msl() + str(self.count)
        if self.kind == "matrix":
            return "%s%dx%d" % (self.elem.elem.msl(), self.count,
                                self.elem.count)
        if self.kind == "array":
            return self.elem.msl()
        return self.kind

    def size(self):
        """in a uniform block"""
        if self.kind == "vector":
            return 16 if self.count > 2 else 4 * self.count
        if self.kind in ("matrix", "array"):
            return self.count * self.elem.size()
        return 4

    def align(self):
        return 16 if self.kind == "vector" and self.count > 2 else \
            8 if self.kind == "vector" else 4

    def scalar(self):
        return self.elem if self.kind == "vector" else self

    def mangled(self):
        return ("Dv%d_f" % self.count) if self.kind == "vector" else "f"


class Shader:
    """One entry point in LLVM IR."""

    INPUT, OUTPUT, UNIFORM, FUNCTION, CONSTANT = 1, 3, 2, 7, 0
    POSITION, VERTEX_INDEX, FRAG_COORD = 0, 42, 15

    def __init__(self, words, name):
        self.entry     = name
        self.names     = {}
        self.members   = {}
        self.decorate  = {}
        self.offsets   = {}
        self.types     = {}
        self.values    = {}      # id: (type, text), text a list for a matrix
        self.pointers  = {}      # id: (kind, type, text)
        self.variables = []
        self.locals    = []
        self.body      = []
        self.declares  = {}
        self.temps     = 0
        self.model     = None
        self.functions = 0
        self.parse(words)

    # -- emitting --

    def temp(self):
        self.temps += 1
        return "%%t%d" % self.temps

    def emit(self, text):
        self.body.append("  " + text)

    def value(self, text):
        name = self.temp()
        self.emit("%s = %s" % (name, text))
        return name

    def call(self, function, result, args):
        """args: (type, text)"""
        self.declares[function] = "declare %s @%s(%s) #1" % (
            result, function, ", ".join(a[0] for a in args))
        return self.value("call %s @%s(%s) #1" % (
            result, function, ", ".join("%s %s" % a for a in args)))

    def splat(self, kind, scalar):
        if kind.kind != "vector":
            return scalar
        one = self.value("insertelement %s undef, %s %s, i32 0"
                         % (kind.ir(), kind.elem.ir(), scalar))
        return self.value("shufflevector %s %s, %s undef, <%d x i32> "
                          "zeroinitializer"
                          % (kind.ir(), one, kind.ir(), kind.count))

    def op(self, name, kind, a, b):
        return self.value("%s fast %s %s, %s" % (name, kind.ir(), a, b))

    def choose(self, test, kind, a, b, yes, no):
        """yes where a `test` b, else no"""
        flags = "<%d x i1>" % kind.count if kind.kind == "vector" else "i1"
        which = self.value("fcmp %s %s %s, %s" % (test, kind.ir(), a, b))
        return self.value("select %s %s, %s %s, %s %s"
                          % (flags, which, kind.ir(), yes, kind.ir(), no))

    def pick(self, test, kind, a, b):
        """a where a `test` b, else b: what min and max are"""
        return self.choose(test, kind, a, b, a, b)

    def zero(self, kind, value=0.0):
        text = floatstr(value)
        if kind.kind == "vector":
            return "<" + ", ".join(["float " + text] * kind.count) + ">"
        return text

    # -- reading --

    def parse(self, words):
        if words[0] != 0x07230203:
            fail("not SPIR-V")
        at = 5
        while at < len(words):
            count = words[at] >> 16
            self.instruction(words[at] & 0xffff, words[at + 1:at + count])
            at += count

    @staticmethod
    def string(words):
        data = struct.pack("<%dI" % len(words), *words)
        return data[:data.index(b"\0")].decode()

    def const(self, ident):
        return int(self.values[ident][1])

    def instruction(self, code, w):
        handler = getattr(self, "op_%d" % code, None)
        if handler:
            handler(w)
        # Capability, ExtInstImport, MemoryModel, ExecutionMode, Source,
        # SourceExtension, FunctionEnd, SelectionMerge, LoopMerge
        elif code not in (17, 11, 14, 16, 3, 4, 56, 247, 246):
            fail("SPIR-V instruction %d is not translated" % code)

    def op_15(self, w):          # EntryPoint
        self.model = {0: "vertex", 4: "fragment"}[w[0]]

    def op_5(self, w):           # Name
        self.names[w[0]] = self.string(w[1:])

    def op_6(self, w):           # MemberName
        self.members[w[0], w[1]] = self.string(w[2:])

    def op_71(self, w):          # Decorate
        self.decorate[w[0], w[1]] = w[2] if len(w) > 2 else True

    def op_72(self, w):          # MemberDecorate
        if w[2] == 35:
            self.offsets[w[0], w[1]] = w[3]
        if w[2] == 11 and w[3] == self.POSITION:
            self.decorate[w[0], "position"] = w[1]

    def op_19(self, w):
        self.types[w[0]] = Type("void")

    def op_20(self, w):
        self.types[w[0]] = Type("bool")

    def op_21(self, w):
        self.types[w[0]] = Type("int")

    def op_22(self, w):
        self.types[w[0]] = Type("float")

    def op_23(self, w):
        self.types[w[0]] = Type("vector", self.types[w[1]], w[2])

    def op_24(self, w):
        self.types[w[0]] = Type("matrix", self.types[w[1]], w[2])

    def op_25(self, w):
        self.types[w[0]] = Type("image")

    def op_27(self, w):
        self.types[w[0]] = Type("sampled")

    def op_28(self, w):
        self.types[w[0]] = Type("array", self.types[w[1]], self.const(w[2]))

    def op_30(self, w):
        self.types[w[0]] = Type("struct", None, w[0],
                                [self.types[t] for t in w[1:]])

    def op_32(self, w):
        self.types[w[0]] = Type("pointer", self.types[w[2]], w[1])

    def op_33(self, w):
        self.types[w[0]] = Type("function")

    def op_43(self, w):          # Constant
        kind = self.types[w[0]]
        text = str(w[2] - (1 << 32) if w[2] >> 31 else w[2]) \
            if kind.kind == "int" else floatstr(
                struct.unpack("<f", struct.pack("<I", w[2]))[0])
        self.values[w[1]] = (kind, text)

    def op_44(self, w):          # ConstantComposite
        kind = self.types[w[0]]
        self.values[w[1]] = (kind, "<" + ", ".join(
            "%s %s" % (kind.elem.ir(), self.values[v][1]) for v in w[2:])
            + ">")

    # -- variables: each is memory, which LLVM then does away with --

    def op_54(self, w):          # Function
        self.functions += 1
        if self.functions > 1:
            fail("more than one function: inline the SPIR-V first")

    def op_59(self, w):          # Variable
        kind    = self.types[w[0]].elem
        ident   = w[1]
        storage = w[2]
        name    = self.names.get(ident, "v%d" % ident)
        if storage == self.FUNCTION:
            self.locals.append("  %%v%d = alloca %s, align 16"
                               % (ident, kind.ir()))
            self.pointers[ident] = ("slot", kind, "%%v%d" % ident)
            return
        self.variables.append((ident, storage, kind, name))
        if storage == self.OUTPUT and kind.kind == "struct":
            self.pointers[ident] = ("block", kind, "%%out%d" % ident)
        elif storage == self.OUTPUT:
            self.pointers[ident] = ("slot", kind, "%%out%d" % ident)
        elif storage == self.INPUT:
            self.pointers[ident] = ("slot", kind, "%%in%d" % ident)
        elif storage == self.CONSTANT:
            self.pointers[ident] = ("texture", kind, ident)
        else:
            self.pointers[ident] = ("buffer", kind, "%%arg%d" % ident)

    def index(self, ident):
        kind, text = self.values[ident]
        return "i32 " + text

    def op_65(self, w):          # AccessChain
        kind = self.types[w[0]].elem
        base = self.pointers[w[2]]
        if base[0] == "block":
            if [self.const(i) for i in w[3:]] \
                    != [self.decorate[base[1].count, "position"]]:
                fail("a built-in output other than the position")
            self.pointers[w[1]] = ("slot", kind, base[2])
            return
        if base[0] not in ("slot", "buffer"):
            fail("an access chain into " + base[0])
        space = " addrspace(1)" if base[0] == "buffer" else ""
        place = self.value("getelementptr inbounds %s%s* %s, i32 0, %s" % (
            base[1].ir(), space, base[2],
            ", ".join(self.index(i) for i in w[3:])))
        self.pointers[w[1]] = (base[0], kind, place)

    def op_61(self, w):          # Load
        kind    = self.types[w[0]]
        pointer = self.pointers[w[2]]
        if pointer[0] == "texture":
            self.pointers[w[1]] = pointer
        elif pointer[0] == "slot":
            self.values[w[1]] = (kind, self.value(
                "load %s* %s, align %d" % (kind.ir(), pointer[2],
                                           kind.align())))
        elif kind.kind == "matrix":
            columns = []
            for i in range(kind.count):
                place = self.value(
                    "getelementptr inbounds %s addrspace(1)* %s, i32 0, "
                    "i32 %d" % (kind.ir(), pointer[2], i))
                columns.append(self.value(
                    "load %s addrspace(1)* %s, align 16"
                    % (kind.elem.ir(), place)))
            self.values[w[1]] = (kind, columns)
        else:
            self.values[w[1]] = (kind, self.value(
                "load %s addrspace(1)* %s, align %d"
                % (kind.ir(), pointer[2], kind.size())))

    def op_62(self, w):          # Store
        pointer    = self.pointers[w[0]]
        kind, text = self.values[w[1]]
        if pointer[0] != "slot":
            fail("a store to " + pointer[0])
        self.emit("store %s %s, %s* %s, align %d"
                  % (kind.ir(), text, kind.ir(), pointer[2], kind.align()))

    # -- values --

    def result(self, w, text):
        self.values[w[1]] = (self.types[w[0]], text)

    def text(self, ident):
        return self.values[ident][1]

    def binary(self, w, name):
        self.result(w, self.op(name, self.types[w[0]], self.text(w[2]),
                               self.text(w[3])))

    def whole(self, w, name):
        self.result(w, self.value("%s %s %s, %s" % (
            name, self.types[w[0]].ir(), self.text(w[2]), self.text(w[3]))))

    def compare(self, w, test):
        kind = self.values[w[2]][0]
        self.result(w, self.value("%s %s %s, %s" % (
            test, kind.ir(), self.text(w[2]), self.text(w[3]))))

    def op_129(self, w):
        self.binary(w, "fadd")

    def op_131(self, w):
        self.binary(w, "fsub")

    def op_133(self, w):
        self.binary(w, "fmul")

    def op_136(self, w):
        self.binary(w, "fdiv")

    def op_128(self, w):
        self.whole(w, "add")

    def op_132(self, w):
        self.whole(w, "mul")

    def op_196(self, w):
        self.whole(w, "shl")

    def op_199(self, w):
        self.whole(w, "and")

    def op_127(self, w):         # FNegate
        kind = self.types[w[0]]
        self.result(w, self.op("fsub", kind, self.zero(kind, -0.0),
                               self.text(w[2])))

    def op_110(self, w):         # ConvertFToS
        self.result(w, self.value("fptosi %s %s to %s" % (
            self.values[w[2]][0].ir(), self.text(w[2]),
            self.types[w[0]].ir())))

    def op_111(self, w):         # ConvertSToF
        self.result(w, self.value("sitofp %s %s to %s" % (
            self.values[w[2]][0].ir(), self.text(w[2]),
            self.types[w[0]].ir())))

    def op_142(self, w):         # VectorTimesScalar
        kind = self.types[w[0]]
        self.result(w, self.op("fmul", kind, self.text(w[2]),
                               self.splat(kind, self.text(w[3]))))

    def op_145(self, w):         # MatrixTimesVector
        kind          = self.types[w[0]]
        columns       = self.text(w[2])
        vkind, vector = self.values[w[3]]
        total         = None
        for i, column in enumerate(columns):
            scale = self.value("shufflevector %s %s, %s undef, <%d x i32> <%s>"
                % (vkind.ir(), vector, vkind.ir(), kind.count,
                   ", ".join(["i32 %d" % i] * kind.count)))
            part  = self.op("fmul", kind, column, scale)
            total = part if total is None else self.op("fadd", kind, total,
                                                       part)
        self.result(w, total)

    def op_148(self, w):         # Dot
        kind = self.values[w[2]][0]
        self.result(w, self.call("air.dot.v%df32" % kind.count, "float",
            ((kind.ir(), self.text(w[2])), (kind.ir(), self.text(w[3])))))

    def op_184(self, w):
        self.compare(w, "fcmp olt")

    def op_186(self, w):
        self.compare(w, "fcmp ogt")

    def op_177(self, w):
        self.compare(w, "icmp slt")

    def op_169(self, w):         # Select
        kind = self.types[w[0]]
        self.result(w, self.value("select i1 %s, %s %s, %s %s" % (
            self.text(w[2]), kind.ir(), self.text(w[3]), kind.ir(),
            self.text(w[4]))))

    def op_79(self, w):          # VectorShuffle
        kind = self.values[w[2]][0]
        self.result(w, self.value("shufflevector %s %s, %s %s, <%d x i32> <%s>"
            % (kind.ir(), self.text(w[2]), kind.ir(), self.text(w[3]),
               len(w) - 4, ", ".join("i32 %d" % i for i in w[4:]))))

    def op_80(self, w):          # CompositeConstruct
        kind  = self.types[w[0]]
        whole = "undef"
        at    = 0
        for part in w[2:]:
            pkind, text = self.values[part]
            for i in range(pkind.count or 1):
                scalar = text
                if pkind.kind == "vector":
                    scalar = self.value("extractelement %s %s, i32 %d"
                                        % (pkind.ir(), text, i))
                whole = self.value("insertelement %s %s, %s %s, i32 %d"
                    % (kind.ir(), whole, kind.elem.ir(), scalar, at))
                at   += 1
        self.result(w, whole)

    def op_81(self, w):          # CompositeExtract
        kind, text = self.values[w[2]]
        if kind.kind != "vector" or len(w) != 4:
            fail("an extract from other than a vector")
        self.result(w, self.value("extractelement %s %s, i32 %d"
                                  % (kind.ir(), text, w[3])))

    def sample(self, w, level):
        ident = self.pointers[w[2]][2]
        self.declares["air.sample_texture_2d.v4f32"] = "declare " \
            + SAMPLE % (TEXTURE, "", SAMPLER, "", "", "", "", "", "") \
            + " #2"
        self.result(w, self.value("call " + SAMPLE % (
            TEXTURE, " %%arg%d" % ident, SAMPLER, " %%samp%d" % ident,
            " " + self.text(w[3]), " false", " zeroinitializer",
            " true" if level else " false", " " + (level or floatstr(0.0)))
            + " #2"))

    def op_87(self, w):          # ImageSampleImplicitLod
        if len(w) > 4:
            fail("a sample with operands")
        self.sample(w, None)

    def op_88(self, w):          # ImageSampleExplicitLod
        if w[4] != 2 or len(w) != 6:
            fail("an explicit sample with other than a level")
        self.sample(w, self.text(w[5]))

    def op_100(self, w):         # Image: of a sampled one
        self.pointers[w[1]] = self.pointers[w[2]]

    def op_95(self, w):          # ImageFetch
        if w[4] != 2 or len(w) != 6:
            fail("a fetch with other than a level")
        ident = self.pointers[w[2]][2]
        self.declares["air.read_texture_2d.v4f32"] = "declare " \
            + READ % (TEXTURE, "", "", "") + " #2"
        self.result(w, self.value("call " + READ % (
            TEXTURE, " %%arg%d" % ident, " " + self.text(w[3]),
            " " + self.text(w[5])) + " #2"))

    def op_12(self, w):          # ExtInst
        kind = self.types[w[0]]
        ir   = kind.ir()
        code = w[3]
        args = [self.text(v) for v in w[4:]]
        tail = ("v%d" % kind.count if kind.kind == "vector" else "") + "f32"
        if code == 4:            # FAbs
            text = self.choose("olt", kind, args[0], self.zero(kind),
                               self.op("fsub", kind, self.zero(kind, -0.0),
                                       args[0]), args[0])
        elif code == 37:         # FMin
            text = self.pick("olt", kind, args[0], args[1])
        elif code == 40:         # FMax
            text = self.pick("ogt", kind, args[0], args[1])
        elif code == 43:         # FClamp
            text = self.pick("olt", kind, self.pick("ogt", kind, args[0],
                                                    args[1]), args[2])
        elif code == 46:         # FMix
            text = self.call("air.mix." + tail, ir,
                             tuple((ir, a) for a in args))
        elif code == 26:         # Pow
            text = self.call("air.fast_pow." + tail, ir,
                             ((ir, args[0]), (ir, args[1])))
        elif code == 27:         # Exp
            text = self.call("air.fast_exp." + tail, ir, ((ir, args[0]),))
        elif code == 31:         # Sqrt
            text = self.call("air.fast_sqrt." + tail, ir, ((ir, args[0]),))
        else:
            fail("extended instruction %d is not translated" % code)
        self.result(w, text)

    # -- flow --

    def op_248(self, w):         # Label
        self.body.append("b%d:" % w[0])

    def op_249(self, w):         # Branch
        self.emit("br label %%b%d" % w[0])

    def op_250(self, w):         # BranchConditional
        self.emit("br i1 %s, label %%b%d, label %%b%d"
                  % (self.text(w[0]), w[1], w[2]))

    def op_245(self, w):         # Phi
        kind = self.types[w[0]]
        self.result(w, self.value("phi %s %s" % (kind.ir(), ", ".join(
            "[ %s, %%b%d ]" % (self.text(w[i]), w[i + 1])
            for i in range(2, len(w), 2)))))

    def op_252(self, w):         # Kill
        self.declares["air.discard_fragment"] = \
            "declare void @air.discard_fragment() #3"
        self.emit("call void @air.discard_fragment() #3")
        self.emit("ret <4 x float> zeroinitializer")

    def op_253(self, w):         # Return
        self.emit("br label %leave")

    # -- the module --

    def builtin(self, ident):
        return self.decorate.get((ident, 11))

    def arguments(self):
        """(IR type, name, metadata) in the order Metal's compiler has them:
        inputs, buffers, textures, samplers"""
        inputs, buffers, textures, samplers, structs = [], [], [], [], []
        def location(v):
            return self.decorate.get((v[0], 30), 0)
        for v in sorted(self.variables, key=location):
            ident, storage, kind, name = v
            if storage != self.INPUT:
                continue
            if self.builtin(ident) == self.VERTEX_INDEX:
                info, tname = '!"air.vertex_id"', "uint"
            elif self.builtin(ident) == self.FRAG_COORD:
                info  = '!"air.position", !"air.center", !"air.no_perspective"'
                tname = kind.msl()
            elif self.builtin(ident) is not None:
                fail("built-in input %d" % self.builtin(ident))
            elif self.model == "vertex":
                info  = ('!"air.vertex_input", !"air.location_index", i32 %d, '
                         'i32 1' % location(v))
                tname = kind.msl()
            else:
                info  = ('!"air.fragment_input", !"generated(%d%s%s)", '
                         '!"air.center", !"air.perspective"'
                         % (len(name), name, kind.mangled()))
                tname = kind.msl()
            inputs.append((kind.ir(), "%%arg%d" % ident, info
                + ', !"air.arg_type_name", !"%s", !"air.arg_name", !"%s"'
                % (tname, name)))
        for ident, storage, kind, name in self.variables:
            binding = self.decorate.get((ident, 33))
            if storage == self.UNIFORM:
                fields = []
                size   = 0
                for i, member in enumerate(kind.members):
                    offset = self.offsets[kind.count, i]
                    if offset != size or member.size() % 16:
                        fail("a gap in " + name)
                    size  += member.size()
                    count  = member.count if member.kind == "array" else 0
                    fields.append('i32 %d, i32 %d, i32 %d, !"%s", !"%s"'
                        % (offset, member.size() // (count or 1), count,
                           member.msl(), self.members[kind.count, i]))
                structs.append("%%b%d = type { %s }" % (kind.count, ", ".join(
                    m.ir() for m in kind.members)))
                buffers.append((
                    "%%b%d addrspace(1)* nocapture readonly" % kind.count,
                    "%%arg%d" % ident,
                    '!"air.buffer", !"air.buffer_size", i32 %d, '
                    '!"air.location_index", i32 %d, i32 1, !"air.read", '
                    '!"air.struct_type_info", !{%s}, !"air.arg_type_size", '
                    'i32 %d, !"air.arg_type_align_size", i32 16, '
                    '!"air.arg_type_name", !"%s", !"air.arg_name", !"%s"'
                    % (size, BUFFER_INDEX[self.model], ", ".join(fields),
                       size, self.names[kind.count], name)))
            elif storage == self.CONSTANT:
                textures.append((TEXTURE + " nocapture readonly",
                    "%%arg%d" % ident,
                    '!"air.texture", !"air.location_index", i32 %d, i32 1, '
                    '!"air.sample", !"air.arg_type_name", '
                    '!"texture2d<float, sample>", !"air.arg_name", !"%s"'
                    % (binding, name)))
                samplers.append((SAMPLER + " nocapture readonly",
                    "%%samp%d" % ident,
                    '!"air.sampler", !"air.location_index", i32 %d, i32 1, '
                    '!"air.arg_type_name", !"sampler", !"air.arg_name", '
                    '!"%sSampler"' % (binding, name)))
        return inputs + buffers + textures + samplers, structs

    def outputs(self):
        """(type, id, metadata), the position first"""
        out = []
        for ident, storage, kind, name in self.variables:
            if storage != self.OUTPUT:
                continue
            if kind.kind == "struct":
                kind = kind.members[self.decorate[kind.count, "position"]]
                out.append((-1, kind, ident, '!"air.position", '
                    '!"air.arg_type_name", !"float4", !"air.arg_name", '
                    '!"position"'))
                continue
            location = self.decorate[ident, 30]
            if self.model == "vertex":
                info = ('!"air.vertex_output", !"generated(%d%s%s)"'
                        % (len(name), name, kind.mangled()))
                info += (', !"air.arg_type_name", !"%s", !"air.arg_name", '
                         '!"%s"' % (kind.msl(), name))
            else:
                info = ('!"air.render_target", i32 %d, '
                        '!"air.arg_type_name", !"%s"' % (location, kind.msl()))
            out.append((location, kind, ident, info))
        return [o[1:] for o in sorted(out, key=lambda o: o[0])]

    def attributes(self):
        """The vertex attributes: (name, location, type), for the container"""
        kinds = {"float": 3, "float2": 4, "float3": 5, "float4": 6}
        if self.model != "vertex":
            return []
        return [(v[3], self.decorate[v[0], 30], kinds[v[2].msl()])
                for v in sorted(self.variables,
                                key=lambda v: self.decorate.get((v[0], 30), 0))
                if v[1] == self.INPUT and self.builtin(v[0]) is None]

    def module(self, triple, sdk):
        args, structs = self.arguments()
        outs          = self.outputs()
        first         = self.body.index(next(b for b in self.body
                                             if not b.startswith(" ")))
        if self.model == "fragment" and len(outs) != 1:
            fail("a fragment function with other than one output")
        result        = outs[0][0].ir() if self.model == "fragment" \
            else "<{ " + ", ".join(o[0].ir() for o in outs) + " }>"
        text  = ['target datalayout = "%s"' % LAYOUT,
                 'target triple = "%s"' % triple, ""]
        text += structs
        text += ["%struct._texture_2d_t = type opaque",
                 "%struct._sampler_t = type opaque", "",
                 "define %s @%s(%s) #0 {" % (
                     result, self.entry,
                     ", ".join("%s %s" % a[:2] for a in args))]
        text += [self.body[first]]
        text += self.locals
        text += ["  %%out%d = alloca %s, align 16" % (o[1], o[0].ir())
                 for o in outs]
        for ident, storage, kind, name in self.variables:
            if storage == self.INPUT:
                text += ["  %%in%d = alloca %s, align 16" % (ident, kind.ir()),
                         "  store %s %%arg%d, %s* %%in%d, align %d" % (
                             kind.ir(), ident, kind.ir(), ident,
                             kind.align())]
        text += self.body[first + 1:]
        text += ["leave:"]
        value = "undef"
        for i, o in enumerate(outs):
            text.append("  %%r%d = load %s* %%out%d, align %d"
                        % (i, o[0].ir(), o[1], o[0].align()))
            if self.model == "vertex":
                text.append("  %%s%d = insertvalue %s %s, %s %%r%d, %d" % (
                    i, result, value, o[0].ir(), i, i))
                value = "%%s%d" % i
        text += ["  ret %s %s" % (result, value if self.model == "vertex"
                                  else "%r0"), "}", ""]
        text += sorted(self.declares.values())
        text += ["",
            "attributes #0 = { %snounwind %s }" % (
                "noduplicate " if self.model == "fragment" else "",
                FUNCTION_ATTRS),
            "attributes #1 = { nounwind readnone }",
            "attributes #2 = { noduplicate nounwind readonly }",
            "attributes #3 = { noduplicate nounwind }", "",
            "!llvm.module.flags = !{!0, !1}",
            "!llvm.ident = !{!2}",
            "!air.version = !{!3}",
            "!air.language_version = !{!4}",
            "!air.compile_options = !{!5, !6, !7}",
            "!air.%s = !{!8}" % self.model,
            '!0 = !{i32 2, !"SDK Version", [2 x i32] [i32 %d, i32 %d]}' % sdk,
            '!1 = !{i32 1, !"wchar_size", i32 4}',
            '!2 = !{!"libretro prboom gen_air.py"}',
            "!3 = !{i32 1, i32 8, i32 0}",
            '!4 = !{!"Metal", i32 1, i32 1, i32 0}',
            '!5 = !{!"air.compile.denorms_disable"}',
            '!6 = !{!"air.compile.fast_math_enable"}',
            '!7 = !{!"air.compile.framebuffer_fetch_disable"}',
            "!8 = !{%s (%s)* @%s, !9, !10}" % (result, ", ".join(
                a[0].split("*")[0] + "*" if "*" in a[0] else a[0]
                for a in args), self.entry),
            "!9 = !{%s}" % ", ".join("!{%s}" % o[2] for o in outs),
            "!10 = !{%s}" % ", ".join("!{i32 %d, %s}" % (i, a[2])
                                      for i, a in enumerate(args)), ""]
        # Metadata had a type then: each string and node is marked, but not
        # what the numbered and the named ones themselves are
        for i, line in enumerate(text):
            if not line.startswith("!"):
                continue
            name, value = line.split(" = ", 1)
            if name[1:].isdigit():
                value = re.sub(r'!(?=["{0-9])', "metadata !", value)
            text[i] = name + " = " + value
        return "\n".join(text)


# ---- LLVM ----------------------------------------------------------------

PASSES = ("-sroa", "-instcombine", "-simplifycfg", "-gvn", "-instcombine",
          "-simplifycfg", "-dce")


def compile_module(text):
    """Bitcode and the text of what is in it"""
    def opt(*options):
        done = subprocess.run((os.environ["OPT"],) + PASSES + options,
                              input=text.encode(), stdout=subprocess.PIPE)
        if done.returncode:
            fail("LLVM does not take\n" + text)
        return done.stdout
    printed = opt("-S").decode()
    code    = opt()
    if "@llvm." in printed or "alloca" in printed:
        fail("something LLVM's own is left\n" + printed)
    # For Apple's systems LLVM puts it in a wrapper of 16 byte units
    if code[:4] != b"\xde\xc0\x17\x0b" or len(code) % 16:
        fail("not wrapped bitcode")
    return code, printed


# ---- .metallib -----------------------------------------------------------

def tag(name, data):
    return name + struct.pack("<H", len(data)) + data


def sized(data, itself=0):
    return struct.pack("<I", len(data) + itself) + data


def metallib(functions, platform):
    """functions: (name, 0 for vertex or 1 for fragment, vertex attributes,
    bitcode). An entry has the tags Apple's metallib writes, in its order:
    MDSZ is the size of the function's bitcode."""
    entries = public = private = code = b""
    for name, stage, attributes, blob in functions:
        infos = b""
        if attributes:
            infos += tag(b"VATT", struct.pack("<H", len(attributes))
                + b"".join(a[0].encode() + b"\0"
                           + struct.pack("<H", a[1] | 0x8000)
                           for a in attributes))
            infos += tag(b"VATY", struct.pack("<H", len(attributes))
                + bytes(a[2] for a in attributes))
        entries += sized(tag(b"NAME", name.encode() + b"\0")
            + tag(b"TYPE", bytes([stage]))
            + tag(b"HASH", hashlib.sha256(blob).digest())
            + tag(b"MDSZ", struct.pack("<Q", len(blob)))
            + tag(b"OFFT", struct.pack("<3Q", len(public), len(private),
                                       len(code)))
            + tag(b"VERS", struct.pack("<4H", 1, 8, 1, 1)) + b"ENDT", 4)
        public  += sized(infos + b"ENDT")
        private += sized(b"ENDT")
        code    += blob
    start    = 88
    at       = start + 4 + len(entries)
    private += bytes(-(at + len(public) + len(private)) % 16)
    places   = (start, len(entries), at, len(public), at + len(public),
                len(private), at + len(public) + len(private), len(code))
    size     = places[6] + places[7]
    return b"MTLB" + struct.pack("<3H2B2H", platform, 2, 2, 0, 0, 0, 0) \
        + struct.pack("<9Q", size, *places) \
        + struct.pack("<I", len(functions)) + entries + public + private + code


# ---- the header ----------------------------------------------------------

def array(name, data):
    lines = ["static const unsigned char %s[] = {" % name]
    for i in range(0, len(data), 16):
        lines.append(" " + " ".join("0x%02x," % b for b in data[i:i + 16]))
    return "\n".join(lines + ["};"])


def main():
    if len(sys.argv) != 5:
        fail("usage: gen_air.py <name> <source> <in.spv> <out.h>")
    name, source, spv, out = sys.argv[1:]
    if not os.environ.get("OPT"):
        fail("OPT has to name the opt of LLVM 3.5")
    probe = subprocess.run(
        (os.environ["OPT"], "-instcombine", "-S"), stdout=subprocess.PIPE,
        input=b"define float @f() {\n  %a = fsub float 60.5, 1280.0\n"
              b"  ret float %a\n}\n").stdout
    if b"ret float -1.219500e+03" not in probe:
        fail("this opt does not fold constants: build it without "
             "optimization, as said above")
    with open(spv, "rb") as f:
        data = f.read()
    with open(source, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    shader = Shader(struct.unpack("<%dI" % (len(data) // 4), data), name)
    by     = subprocess.run((os.environ["OPT"], "--version"),
                            stdout=subprocess.PIPE).stdout.decode()
    by     = re.search(r"LLVM version [0-9.]+", by)
    keep   = os.environ.get("KEEP")
    text   = ["/* %s - made by tools/hw_shaders/compile.sh, do not edit"
              % os.path.basename(source),
              " * built by: tools/hw_shaders/gen_air.py, opt of %s"
              % (by.group(0) if by else "LLVM"),
              " * source-sha256: " + digest,
              " */"]
    for target, triple, sdk, platform in TARGETS:
        code, printed = compile_module(shader.module(triple, sdk))
        blob = metallib([(name, 0 if shader.model == "vertex" else 1,
                          shader.attributes(), code)], platform)
        # TARGET_OS_IPHONE is tvOS as well
        text += [{"ios": "#if TARGET_OS_IPHONE", "macos": "#else"}[target],
                 array("air_" + name, blob)]
        if keep:
            with open(os.path.join(keep, "%s.%s.ll" % (name, target)),
                      "w") as f:
                f.write(printed)
            with open(os.path.join(keep, "%s.%s.metallib" % (name, target)),
                      "wb") as f:
                f.write(blob)
    text += ["#endif", ""]
    with open(out, "w") as f:
        f.write("\n".join(text))


main()
