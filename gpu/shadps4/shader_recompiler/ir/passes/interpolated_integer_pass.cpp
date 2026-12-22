// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <cstdio>
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/program.h"

namespace Shader::Optimization {

namespace {
bool IsTruncation(IR::Opcode op) {
    switch (op) {
    case IR::Opcode::ConvertU32F32:
    case IR::Opcode::ConvertS32F32:
    case IR::Opcode::FPTrunc32:
    case IR::Opcode::FPFloor32:
        return true;
    default:
        return false;
    }
}

bool IsInterpolatedParam(const Info& info, const IR::Value& value) {
    if (value.IsImmediate()) {
        return false;
    }
    const IR::Inst* inst = value.TryInst();
    if (!inst || inst->GetOpcode() != IR::Opcode::GetAttribute) {
        return false;
    }
    const IR::Attribute attr = inst->Arg(0).Attribute();
    if (!IR::IsParam(attr)) {
        return false;
    }
    const u32 index = static_cast<u32>(attr) - static_cast<u32>(IR::Attribute::Param0);
    if (index >= info.fs_interpolation.size()) {
        return false;
    }
    const Qualifier primary = info.fs_interpolation[index].primary;
    return primary != Qualifier::Flat && primary != Qualifier::PerVertex;
}
} // namespace

void InterpolatedIntegerPass(IR::Program& program) {
    u32 patched = 0;
    for (IR::Block* const block : program.blocks) {
        for (IR::Inst& inst : block->Instructions()) {
            if (!IsTruncation(inst.GetOpcode()) || !IsInterpolatedParam(program.info, inst.Arg(0))) {
                continue;
            }
            IR::IREmitter ir{*block, IR::Block::InstructionList::s_iterator_to(inst)};
            const IR::F32 value{inst.Arg(0)};
            // value * (1 + 2^-16): away from zero, so truncation of either sign lands on the
            // integer the vertices held.
            const IR::F32 nudged{ir.FPMul(value, ir.Imm32(1.0f + 1.0f / 65536.0f))};
            inst.SetArg(0, nudged);
            ++patched;
        }
    }
    if (patched) {
        static std::atomic<u32> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 32) {
            std::printf("Shader: interpolated integer fix, %u truncations in %016llx\n", patched,
                        static_cast<unsigned long long>(program.info.pgm_hash));
        }
    }
}

} // namespace Shader::Optimization
