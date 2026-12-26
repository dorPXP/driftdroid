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

    [Fact]
    public void OtherInstructionsAreRejected()
    {
        Assert.False(PpcLifter.IsSupportedRuntimePatchedWord(0x38000005)); // li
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

    private static Dictionary<string, uint> Run(uint address, uint original, uint current, out uint? callTarget)
    {
        var lifted = new PpcLifter().Lift([PpcInstruction.Synthetic(address, original, "patched", [])],
            runtimePatchedInstructions: new HashSet<uint> { address });
        var registers = new Dictionary<string, uint> { ["r27"] = 100 };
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
