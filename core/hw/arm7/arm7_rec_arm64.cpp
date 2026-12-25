/*
	Copyright 2020 flyinghead
	Copyright 2026 Edward Li

	This file is part of flycast.

    flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with flycast.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "build.h"

#if HOST_CPU == CPU_ARM64 && FEAT_AREC != DYNAREC_NONE

#include "arm7_rec.h"
#include "oslib/virtmem.h"

#include <aarch64/macro-assembler-aarch64.h>

#include <deque>

namespace aica::arm::recompiler
{
using namespace vixl::aarch64;

static u32 dispatchOffset;
static u32 exitOffset;

constexpr u32 V_BIT = 28;
constexpr u32 C_BIT = 29;
constexpr u32 Z_BIT = 30;

// The code calls nothing, so it only needs registers that don't have to be saved.
// w5 and w6 are only used inside each function, x16 and x17 by vixl.
static const Register hostRegs[] = { w0, w1, w2, w3, w4, w9, w10, w11, w12 };
static const Register& statePointer = x7;
static const Register& entryPointTable = x8;
static const Register& armRegs = x13;
static const Register& ram = x14;
static const Register& nextFreeTable = x15;

class Arm64Emitter : public Emitter, private MacroAssembler
{
	using HostLabel = vixl::aarch64::Label;
	using HostOperand = vixl::aarch64::Operand;

	std::deque<HostLabel> labels;
	const u32 start;	// from the start of the cache

	static const Register& host(Reg reg) {
		return hostRegs[(int)reg];
	}
	static Register host64(Reg reg) {
		return hostRegs[(int)reg].X();
	}
	static HostOperand host(const recompiler::Operand& op) {
		return op.isImm() ? HostOperand(op.imm) : HostOperand(host(op.reg));
	}
	static MemOperand armReg(int reg) {
		return MemOperand(armRegs, reg * 4);
	}
	static MemOperand flags() {
		return armReg(RN_PSR_FLAGS);
	}

public:
	Arm64Emitter(void *code, size_t size)
		: MacroAssembler((vixl::byte *)code, size, PositionDependentCode), start((u32)((u8 *)code - codeCache)) {}

	Emitter::Label newLabel() override {
		labels.emplace_back();
		return (Emitter::Label)labels.size() - 1;
	}
	void bind(Emitter::Label label) override {
		Bind(&labels[label]);
	}
	void jump(Emitter::Label label) override {
		B(&labels[label]);
	}
	void jumpToCode(u32 offset) override
	{
		HostLabel label;
		BindToOffset(&label, (ptrdiff_t)offset - start);
		B(&label);
	}
	u32 offset() override {
		return start + (u32)GetCursorOffset();
	}
	void finish() override
	{
		FinalizeCode();
		u8 *begin = codeCache + start;
		u8 *end = begin + GetSizeOfCodeGenerated();
		virtmem::flush_cache(begin + rx_offset, end + rx_offset, begin, end);
	}

	void runtime() override
	{
		HostLabel cacheStart, exitLabel;
		Bind(&cacheStart);
		Mov(w0, Result::Compile);
		B(&exitLabel);

		runCode = (RunFunction)(codeCache + offset() + rx_offset);
		Mov(statePointer, x0);
		Ldr(ram, MemOperand(statePointer, offsetof(State, ram)));
		Ldr(nextFreeTable, MemOperand(statePointer, offsetof(State, nextFree)));
		Ldr(host(NOW), MemOperand(statePointer, offsetof(State, now)));
		Ldr(host(LAST), MemOperand(statePointer, offsetof(State, last)));
		Ldr(host(BEFORE), MemOperand(statePointer, offsetof(State, beforeLast)));
		Ldr(host(STEPS), MemOperand(statePointer, offsetof(State, internalSteps)));
		Mov(armRegs, (uintptr_t)&arm_Reg[0]);
		Mov(entryPointTable, (uintptr_t)&entryPoints[0]);
		Ldr(host(R0), armReg(R15_ARM_NEXT));

		// Continues at the address in R0
		dispatchOffset = offset();
		HostLabel inside;
		Str(host(R0), armReg(R15_ARM_NEXT));
		Tst(host(R0), ~(ARAM_SIZE - 4));
		B(&inside, eq);
		Mov(w0, Result::Interpret);
		B(&exitLabel);
		Bind(&inside);
		Ldr(w5, MemOperand(entryPointTable, host64(R0)));
		Adr(x6, &cacheStart);
		Add(x5, x5, x6);
		Br(x5);

		Bind(&exitLabel);
		exitOffset = offset();
		Str(host(NOW), MemOperand(statePointer, offsetof(State, now)));
		Str(host(LAST), MemOperand(statePointer, offsetof(State, last)));
		Str(host(BEFORE), MemOperand(statePointer, offsetof(State, beforeLast)));
		Str(host(STEPS), MemOperand(statePointer, offsetof(State, internalSteps)));
		Ret();
	}
	void dispatch() override {
		jumpToCode(dispatchOffset);
	}
	void exit(u32 pc, Result result) override
	{
		Mov(w5, pc);
		Str(w5, armReg(R15_ARM_NEXT));
		Mov(w0, result);
		jumpToCode(exitOffset);
	}

	void jumpIfChanged(u32 pc, u32 opcode, Emitter::Label label) override
	{
		Ldr(w5, MemOperand(ram, pc));
		Mov(w6, opcode);
		Cmp(w5, w6);
		B(&labels[label], ne);
	}
	void jumpIfConditionFails(u32 condition, Emitter::Label label) override
	{
		if (condition == 15)
		{
			B(&labels[label]);
			return;
		}
		Ldr(w5, flags());
		if (condition < 8)
		{
			static const u32 bits[] = { Z_BIT, C_BIT, 31, V_BIT };
			Tst(w5, 1u << bits[condition / 2]);
			B(&labels[label], (condition & 1) ? ne : eq);
		}
		else
		{
			Msr(NZCV, x5);
			B(&labels[label], (Condition)(condition ^ 1));
		}
	}
	void jumpIfAbove(Reg reg, u32 imm, Emitter::Label label) override
	{
		Cmp(host(reg), imm);
		B(&labels[label], hi);
	}
	void jumpIfBitSet(Reg reg, int bit, Emitter::Label label) override
	{
		Tst(host(reg), 1u << bit);
		B(&labels[label], ne);
	}

	void mov(Reg rd, recompiler::Operand op) override
	{
		if (op.isImm())
			Mov(host(rd), op.imm);
		else
			Mov(host(rd), host(op.reg));
	}
	void add(Reg rd, Reg rs, int imm) override
	{
		if (imm == 0)
			mov(rd, rs);
		else
			Add(host(rd), host(rs), imm);
	}
	void invert(Reg reg) override {
		Mvn(host(reg), host(reg));
	}
	void mul(Reg rd, Reg rs) override {
		Mul(host(rd), host(rd), host(rs));
	}
	void alu(Alu op, Reg rd, recompiler::Operand operand, bool setFlags) override
	{
		const Register& r = host(rd);
		if (op == Alu::ADC || op == Alu::SBC)
		{
			Ldr(w5, flags());
			Msr(NZCV, x5);
		}
		switch (op)
		{
		case Alu::AND: And(r, r, host(operand)); break;
		case Alu::EOR: Eor(r, r, host(operand)); break;
		case Alu::ORR: Orr(r, r, host(operand)); break;
		case Alu::BIC: Bic(r, r, host(operand)); break;
		case Alu::ADD: if (setFlags) Adds(r, r, host(operand)); else Add(r, r, host(operand)); break;
		case Alu::SUB: if (setFlags) Subs(r, r, host(operand)); else Sub(r, r, host(operand)); break;
		case Alu::ADC: if (setFlags) Adcs(r, r, host(operand)); else Adc(r, r, host(operand)); break;
		case Alu::SBC: if (setFlags) Sbcs(r, r, host(operand)); else Sbc(r, r, host(operand)); break;
		}
		if (setFlags)
		{
			Mrs(x5, NZCV);
			Str(w5, flags());
		}
	}
	void shift(Shift type, Reg reg, u32 amount) override
	{
		const Register& r = host(reg);
		switch (type)
		{
		case Shift::LSL: Lsl(r, r, amount); break;
		case Shift::LSR: Lsr(r, r, amount); break;
		case Shift::ASR: Asr(r, r, amount); break;
		case Shift::ROR: Ror(r, r, amount); break;
		}
	}
	void shift(Shift type, Reg reg, Reg amount, Reg carry) override
	{
		const Register& r = host(reg);
		// 64 bits hold the result and the last bit that was shifted out
		const Register x = r.X();
		And(w5, host(amount), 0xff);
		if (type != Shift::ROR)
		{
			Mov(w6, 33);
			Cmp(w5, w6);
			Csel(w5, w5, w6, ls);
		}
		if (type == Shift::ROR)
		{
			Ror(r, r, w5);
			if (carry != NO_REG)
				getBit(carry, reg, 31);
		}
		else if (type == Shift::LSL)
		{
			Lsl(x, x, x5);
			if (carry != NO_REG)
				Ubfx(host64(carry), x, 32, 1);
			Mov(r, r);
		}
		else
		{
			if (type == Shift::ASR)
				Sxtw(x, r);
			Lsl(x, x, 1);
			if (type == Shift::ASR)
				Asr(x, x, x5);
			else
				Lsr(x, x, x5);
			if (carry != NO_REG)
				getBit(carry, reg, 0);
			Ubfx(x, x, 1, 32);
		}
		if (carry != NO_REG)
		{
			// no change if the amount is 0
			Ldr(w6, flags());
			Ubfx(w6, w6, C_BIT, 1);
			Cmp(w5, 0);
			Csel(host(carry), w6, host(carry), eq);
		}
	}
	void rrx(Reg reg) override
	{
		Ldr(w5, flags());
		Lsr(w5, w5, C_BIT);
		Extr(host(reg), w5, host(reg), 1);
	}
	void getBit(Reg rd, Reg rs, int bit) override {
		Ubfx(host(rd), host(rs), bit, 1);
	}
	void logicFlags(Reg result, recompiler::Operand carry) override
	{
		const bool setCarry = carry.isImm() || carry.isReg();
		Ldr(w5, flags());
		And(w5, w5, setCarry ? 1u << V_BIT : 3u << V_BIT);
		And(w6, host(result), 0x80000000);
		Orr(w5, w5, w6);
		Cmp(host(result), 0);
		Cset(w6, eq);
		Orr(w5, w5, HostOperand(w6, LSL, Z_BIT));
		if (carry.isReg())
			Orr(w5, w5, HostOperand(host(carry.reg), LSL, C_BIT));
		else if (carry.imm != 0)
			Orr(w5, w5, 1u << C_BIT);
		Str(w5, flags());
	}
	void multiplySteps(Reg rd, Reg rs) override
	{
		// 8 bits per step, not counting leading bits that are equal to the sign
		Eor(w5, host(rs), HostOperand(host(rs), ASR, 31));
		Orr(w5, w5, 1);
		Clz(w5, w5);
		Eor(w5, w5, 31);
		Lsr(w5, w5, 3);
		Add(host(rd), w5, 1);
	}

	void loadArmReg(Reg rd, int reg) override {
		Ldr(host(rd), armReg(reg));
	}
	void storeArmReg(int reg, recompiler::Operand value) override
	{
		if (value.isImm())
		{
			Mov(w5, value.imm);
			Str(w5, armReg(reg));
		}
		else
			Str(host(value.reg), armReg(reg));
	}
	void nextFree(Reg rd, Reg time, int offset) override
	{
		if (offset == 0)
			Ldrb(host(rd), MemOperand(nextFreeTable, host64(time)));
		else
		{
			Add(x5, nextFreeTable, host64(time));
			Ldrb(host(rd), MemOperand(x5, offset));
		}
	}
	void loadRam(Reg rd, Reg address, int offset, bool isByte) override
	{
		if (offset == 0 && isByte)
			Ldrb(host(rd), MemOperand(ram, host64(address)));
		else if (offset == 0)
			Ldr(host(rd), MemOperand(ram, host64(address)));
		else
		{
			Add(x5, ram, host64(address));
			Ldr(host(rd), MemOperand(x5, offset));
		}
	}
	void storeRam(Reg address, int offset, Reg value, bool isByte) override
	{
		if (offset == 0 && isByte)
			Strb(host(value), MemOperand(ram, host64(address)));
		else if (offset == 0)
			Str(host(value), MemOperand(ram, host64(address)));
		else
		{
			Add(x5, ram, host64(address));
			Str(host(value), MemOperand(x5, offset));
		}
	}
	void rotateLoaded(Reg reg, Reg address) override
	{
		Lsl(w5, host(address), 3);
		Ror(host(reg), host(reg), w5);
	}
};

std::unique_ptr<Emitter> newEmitter(void *code, size_t size) {
	return std::make_unique<Arm64Emitter>(code, size);
}

void clearUnwindInfo() {
}

} // namespace aica::arm::recompiler
#endif
