using Translator.Core.Disassembly;
using Translator.Core.Ir;

namespace Translator.Core.Lifting;

/// <summary>
/// Instructions a mod rewrites while the game is running. Translated code cannot follow such a
/// write, so each declared address (<c>runtime_patched_instructions</c> in recomp.yml) is lifted to
/// code that reads the current instruction word from guest memory instead of baking it in. Only two
/// shapes are supported, and the runtime accepts writes to these addresses only when they keep that
/// shape: <c>addi rD, rA, imm</c> with a changing immediate, and <c>bl target</c> switched
/// between <c>nop</c> and <c>bl</c>.
/// </summary>
public sealed partial class PpcLifter
{
    public static bool IsSupportedRuntimePatchedWord(uint word) => IsAddi(word) || IsSwitchableCall(word);

    /// <summary>addi with a real source register; <c>li</c> (rA = 0) reads no register.</summary>
    private static bool IsAddi(uint word) => word >> 26 == 14 && ((word >> 16) & 31) != 0;

    /// <summary>
    /// Relative <c>bl</c> (opcode 18, AA = 0, LK = 1), or the <c>nop</c> of a call that the mod's own
    /// static patch ships switched off and turns on later.
    /// </summary>
    public static bool IsSwitchableCall(uint word) =>
        word == 0x60000000u || (word & 0xFC000003u) == 0x48000001u;

    private static IReadOnlyList<IrInstruction> LiftRuntimePatched(PpcInstruction ins)
    {
        var temp = $"addr_patched_{ins.Address:X8}_loc";
        var pointer = $"addr_patched_{ins.Address:X8}_ea";
        if (IsAddi(ins.Word))
        {
            return
            [
                new IrAssign(pointer, IrValue.Imm(unchecked((int)ins.Address))),
                new IrLoad(temp, new IrAddress(pointer, 0), 4),
                new IrBinary(temp, IrValue.Register(temp), IrValue.Imm(16), "shl"),
                new IrBinary(temp, IrValue.Register(temp), IrValue.Imm(16), "sar"),
                new IrBinary($"r{(ins.Word >> 21) & 31}", IrValue.Register($"r{(ins.Word >> 16) & 31}"),
                    IrValue.Register(temp), "add"),
            ];
        }
        if (IsSwitchableCall(ins.Word))
        {
            // The displacement field of a nop is zero, so a switched-off call targets its own
            // address, where the generated mod code registers a function that just returns.
            return
            [
                new IrAssign(pointer, IrValue.Imm(unchecked((int)ins.Address))),
                new IrLoad(temp, new IrAddress(pointer, 0), 4),
                new IrBinary(temp, IrValue.Register(temp), IrValue.Imm(0x03FFFFFC), "and"),
                new IrBinary(temp, IrValue.Register(temp), IrValue.Imm(6), "shl"),
                new IrBinary(temp, IrValue.Register(temp), IrValue.Imm(6), "sar"),
                new IrBinary(temp, IrValue.Register(temp), IrValue.Imm(unchecked((int)ins.Address)), "add"),
                new IrAssign("lr", IrValue.Imm((int)ins.EndAddress)),
                new IrIndirectCall(string.Empty, IrValue.Register(temp), AbiCallArguments),
            ];
        }
        throw new InvalidDataException(
            $"Runtime-patched instruction 0x{ins.Address:X8} (0x{ins.Word:X8}) is not addi, bl or nop.");
    }
}
