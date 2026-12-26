using Translator.Core.Disassembly;
using Translator.Core.Ir;
using Translator.Core.Lifting;
using Xunit;

namespace Translator.Tests;

/// <summary>Evaluates the lifted IR for the shapes Item Fever 1.1.2 rewrites while running.</summary>
public sealed class RuntimePatchedInstructionTests
{
    private const uint AddiAddress = 0x8079992C;
    private const uint CallAddress = 0x807A7B94;

    [Theory]
    [InlineData(0x381BFFE2u, 70)]   // as shipped: r0 = r27 - 30
    [InlineData(0x381BFF9Cu, 0)]    // rewritten: r0 = r27 - 100
    [InlineData(0x381B0005u, 105)]
    public void AddiReadsItsCurrentImmediate(uint current, int expected)
    {
        var registers = Run(AddiAddress, 0x381BFFE2, current, out _);
        Assert.Equal(expected, unchecked((int)registers["r0"]));
    }

    [Theory]
    [InlineData(0x4BDAF839u, 0x4BDAF839u, 0x805573CCu)]
    [InlineData(0x4BDAF839u, 0x60000000u, CallAddress)] // switched off: the generated do-nothing function
    [InlineData(0x60000000u, 0x60000000u, CallAddress)] // Item Fever ships it switched off
    [InlineData(0x60000000u, 0x4BDAF839u, 0x805573CCu)] // and switches it on
    [InlineData(0x4BDAF839u, 0x48000101u, CallAddress + 0x100)]
    public void CallFollowsItsCurrentWord(uint shipped, uint current, uint expectedTarget)
    {
        var registers = Run(CallAddress, shipped, current, out var target);
        Assert.Equal(expectedTarget, target);
        Assert.Equal(CallAddress + 4, registers["lr"]);
    }

    [Theory]
    [InlineData(0x38600004u, 4u)]     // MKW Deluxe: li r3, 4 ...
    [InlineData(0x3860087Eu, 0x87Eu)] // ... or li r3, 0x87E
    [InlineData(0x3860FFFFu, 0xFFFFFFFFu)]
    public void LiReadsItsCurrentImmediate(uint current, uint expected) =>
        Assert.Equal(expected, Run(0x80633D4C, 0x38600004, current, out _)["r3"]);

    [Theory]
    [InlineData(0x540017FEu, 0x40000000u, 1u)] // rlwinm r0, r0, 2, 31, 31 picks one bit
    [InlineData(0x540017FEu, 0xBFFFFFFFu, 0u)]
    [InlineData(0x38000000u, 0x40000000u, 0u)] // li r0, 0
    [InlineData(0x38000000u, 0xFFFFFFFFu, 0u)]
    public void RlwinmCanBeSwitchedToZero(uint current, uint input, uint expected) =>
        Assert.Equal(expected, Run(0x807CB2F0, 0x540017FE, current, out _, input)["r0"]);

    [Theory]
    [InlineData(0x5400003Eu, 0x12345678u)] // no rotation, full mask
    [InlineData(0x5400C63Eu, 0x12345678u)] // rlwinm r0, r0, 24, 24, 31
    [InlineData(0x54008708u, 0x9ABCDEF1u)] // mask that wraps around (28..4)
    public void RlwinmMatchesTheInstruction(uint word, uint input)
    {
        var (sh, mb, me) = ((int)(word >> 11) & 31, (int)(word >> 6) & 31, (int)(word >> 1) & 31);
        var rotated = System.Numerics.BitOperations.RotateLeft(input, sh);
        uint mask = 0;
        for (var bit = mb; ; bit = (bit + 1) & 31)
        {
            mask |= 0x80000000u >> bit;
            if (bit == me) break;
        }
        Assert.Equal(rotated & mask, Run(0x807CB2F0, word, word, out _, input)["r0"]);
    }

    [Fact]
    public void OtherInstructionsAreRejected()
    {
        Assert.False(PpcLifter.IsSupportedRuntimePatchedWord(0x546017FE)); // rlwinm into another register
        Assert.False(PpcLifter.IsSupportedRuntimePatchedWord(0x48000000)); // b
        Assert.Throws<InvalidDataException>(() => Run(AddiAddress, 0x901E042C, 0x901E042C, out _));
    }

    [Fact]
    public void UndeclaredInstructionsKeepTheirOrdinaryLifting()
    {
        var instruction = PpcInstruction.Synthetic(AddiAddress, 0x60000000, "nop", []);
        Assert.Empty(Assert.Single(new PpcLifter().Lift([instruction],
            runtimePatchedInstructions: new HashSet<uint> { CallAddress })).Ir);
    }

    private static Dictionary<string, uint> Run(uint address, uint original, uint current, out uint? callTarget,
        uint r0 = 0)
    {
        var lifted = new PpcLifter().Lift([PpcInstruction.Synthetic(address, original, "patched", [])],
            runtimePatchedInstructions: new HashSet<uint> { address });
        var registers = new Dictionary<string, uint> { ["r27"] = 100, ["r0"] = r0 };
        uint? target = null;
        uint Value(IrValue value) => value.RegisterName is { } name ? registers[name] : unchecked((uint)value.Constant!.Value);
        foreach (var ir in Assert.Single(lifted).Ir)
        {
            switch (ir)
            {
                case IrAssign assign:
                    registers[assign.Destination] = Value(assign.Value);
                    break;
                case IrLoad load:
                    Assert.Equal(address, registers[load.Address.Base] + (uint)load.Address.Offset);
                    Assert.Equal(4, load.SizeBytes);
                    registers[load.Destination] = current;
                    break;
                case IrBinary binary:
                    var (left, right) = (Value(binary.Left), Value(binary.Right));
                    registers[binary.Destination] = binary.Op switch
                    {
                        "add" => unchecked(left + right),
                        "and" => left & right,
                        "or" => left | right,
                        "shr" => left >> (int)right,
                        "shl" => left << (int)right,
                        "sar" => (uint)((int)left >> (int)right),
                        _ => throw new InvalidOperationException(binary.Op),
                    };
                    break;
                case IrIndirectCall call:
                    target = Value(call.Target);
                    break;
                default:
                    throw new InvalidOperationException(ir.GetType().Name);
            }
        }
        callTarget = target;
        return registers;
    }
}
