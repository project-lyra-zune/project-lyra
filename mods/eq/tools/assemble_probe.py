#!/usr/bin/env python3
"""Assemble the preprocessed ARMv4T veneer with LLVM 19's ARM MC backend."""
import ctypes as c
import subprocess
import sys

llvm = c.CDLL("libLLVM-19.so")
P, S, U = c.c_void_p, c.c_char_p, c.c_uint


def api(name, result, *args):
    function = getattr(llvm, "LLVM" + name)
    function.restype = result
    function.argtypes = args
    return function


def main(source, output, *defines):
    assembly = subprocess.check_output(["cc", "-E", "-P", "-x", "assembler-with-cpp", *defines, source])
    for component in ("TargetInfo", "Target", "TargetMC", "AsmPrinter", "AsmParser"):
        api("InitializeARM" + component, None)()
    triple = b"armv4t-none-eabi"
    target, error = P(), S()
    if api("GetTargetFromTriple", c.c_int, S, c.POINTER(P), c.POINTER(S))(
        triple, c.byref(target), c.byref(error)
    ):
        raise RuntimeError(error.value)
    machine = api("CreateTargetMachine", P, P, S, S, S, U, U, U)(
        target, triple, b"arm7tdmi", b"", 2, 0, 0
    )
    module = api("ModuleCreateWithName", P, S)(b"eq_probe_thumb")
    api("SetTarget", None, P, S)(module, triple)
    api("SetModuleInlineAsm2", None, P, S, c.c_size_t)(module, assembly, len(assembly))
    emit = api("TargetMachineEmitToFile", c.c_int, P, P, S, U, c.POINTER(S))
    if emit(machine, module, output.encode(), 1, c.byref(error)):
        raise RuntimeError(error.value)


if __name__ == "__main__":
    main(*sys.argv[1:])
