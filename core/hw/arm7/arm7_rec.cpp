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

#if FEAT_AREC != DYNAREC_NONE

#include "arm7_rec.h"
#include "hw/aica/aica_if.h"
#include "oslib/virtmem.h"

#include <map>
#include <vector>

namespace aica::arm::recompiler
{

constexpr int MAX_INSTRUCTIONS = 32;		// compiled at a time
constexpr u32 MAX_CODE_SIZE = 128_KB;		// for that many, more than enough

DECLARE_CODE_CACHE(ARM7_TCB, CACHE_SIZE)

u8 *codeCache;
ptrdiff_t rx_offset;
u32 entryPoints[ARAM_SIZE_MAX / 4];
RunFunction runCode;

static u32 opcodes[ARAM_SIZE_MAX / 4];	// what was compiled
static std::vector<u32> compiled;		// addresses with an entry point
static u32 codeSize;

static u32 readOpcode(u32 pc) {
	return *(u32 *)&aica_ram[pc];
}

class Compiler
{
	Emitter& e;
	u32 pc = 0;
	u32 opcode = 0;
	std::map<u32, Emitter::Label> targets;
	Emitter::Label interpretLabel = -1;
	Emitter::Label changedLabel = -1;
	Emitter::Label sampleEndLabel = -1;
	struct Exit {
		Emitter::Label label;
		u32 pc;
		Result result;
	};
	std::vector<Exit> exits;

	Emitter::Label exitLabel(Emitter::Label& label, Result result)
	{
		if (label == -1)
		{
			label = e.newLabel();
			exits.push_back({ label, pc, result });
		}
		return label;
	}
	Emitter::Label toInterpreter() { return exitLabel(interpretLabel, Interpret); }
	Emitter::Label changed() { return exitLabel(changedLabel, Compile); }
	Emitter::Label sampleEnd() { return exitLabel(sampleEndLabel, SampleEnd); }

	// The steps of an instruction, as in the interpreter. The start of each one is a register + offset.
	class Steps
	{
		struct Time { Reg reg; int offset; };
		Compiler& c;
		Time now { NOW, 0 };
		Time last { LAST, 0 };
		Time beforeLast { BEFORE, 0 };
		int accesses = 0;
		int internalSteps = 0;

		void step(Time start, int length)
		{
			beforeLast = last;
			last = start;
			now = { start.reg, start.offset + length };
		}

	public:
		Steps(Compiler& c) : c(c) {
			access();	// fetches the instruction
		}

		void access(int count = 1)
		{
			for (; count > 0; count--)
			{
				const Reg reg = (Reg)(R0 + accesses++ % 3);
				c.e.nextFree(reg, now.reg, now.offset);
				step({ reg, 0 }, 2);
				internalSteps = 0;
			}
		}

		void internal()
		{
			step(now, 1);
			internalSteps++;
		}

		void end()
		{
			c.e.jumpIfAbove(now.reg, LAST_END - now.offset, c.sampleEnd());
			c.e.add(BEFORE, beforeLast.reg, beforeLast.offset);
			c.e.add(LAST, last.reg, last.offset);
			c.e.add(NOW, now.reg, now.offset);
			c.e.mov(STEPS, (u32)internalSteps);
		}
	};
	friend class Steps;

	void loadReg(Reg rd, int armReg, u32 pcOffset = 8)
	{
		if (armReg == RN_PC)
			e.mov(rd, pc + pcOffset);
		else
			e.loadArmReg(rd, armReg);
	}

	void jumpTo(u32 target)
	{
		if ((target & 3) != 0 || target >= ARAM_SIZE)
		{
			e.exit(target, Interpret);
			return;
		}
		if (entryPoints[target / 4] != 0)
		{
			e.jumpToCode(entryPoints[target / 4]);
			return;
		}
		auto it = targets.find(target);
		if (it == targets.end())
			it = targets.emplace(target, e.newLabel()).first;
		e.jump(it->second);
	}

	bool multiply()
	{
		const int rd = (opcode >> 16) & 15;
		const int rn = (opcode >> 12) & 15;
		const int rs = (opcode >> 8) & 15;
		const int rm = opcode & 15;
		const bool accumulate = opcode & (1 << 21);
		if (rd == RN_PC || rs == RN_PC || rm == RN_PC || (accumulate && rn == RN_PC))
			return false;
		e.loadArmReg(R3, rs);
		e.multiplySteps(R1, R3);
		e.nextFree(R0, NOW, 0);
		e.alu(Alu::ADD, R0, R1);
		e.jumpIfAbove(R0, LAST_END - 2, sampleEnd());
		e.add(BEFORE, R0, 1);
		e.add(LAST, R0, 2);
		e.add(NOW, R0, 2);
		e.mov(STEPS, R1);

		e.loadArmReg(R0, rm);
		e.loadArmReg(R1, rs);
		e.mul(R0, R1);
		if (accumulate)
		{
			e.loadArmReg(R1, rn);
			e.alu(Alu::ADD, R0, R1);
		}
		e.storeArmReg(rd, R0);
		if (opcode & (1 << 20))
			e.logicFlags(R0, NO_REG);
		return true;
	}

	bool dataProcessing(bool& jumps)
	{
		enum { AND, EOR, SUB, RSB, ADD, ADC, SBC, RSC, TST, TEQ, CMP, CMN, ORR, MOV, BIC, MVN };

		const int op = (opcode >> 21) & 15;
		const bool setFlags = opcode & (1 << 20);
		const bool immediate = opcode & (1 << 25);
		const bool shiftByReg = !immediate && (opcode & 0x10);
		const int rn = (opcode >> 16) & 15;
		const int rd = (opcode >> 12) & 15;
		const int rs = (opcode >> 8) & 15;
		const int rm = opcode & 15;
		const bool compare = op >= TST && op <= CMN;
		const bool logical = op <= EOR || op == TST || op == TEQ || op >= ORR;

		if (shiftByReg && ((opcode & 0x80) || rs == RN_PC))		// not a data processing instruction, or unusual
			return false;
		if (compare && !setFlags)	// MRS, MSR
			return false;
		if (rd == RN_PC && setFlags)	// back to the previous mode
			return false;

		Steps steps(*this);
		if (shiftByReg)
			steps.internal();
		if (rd == RN_PC)
			steps.access(2);
		steps.end();

		// second operand
		const u32 pcOffset = shiftByReg ? 12 : 8;
		const bool needCarry = setFlags && logical;
		Operand op2 = R1;
		Operand carry = NO_REG;
		if (immediate)
		{
			const int rotate = (opcode >> 7) & 0x1e;
			u32 v = opcode & 0xff;
			if (rotate != 0)
			{
				v = (v >> rotate) | (v << (32 - rotate));
				carry = v >> 31;
			}
			op2 = v;
		}
		else
		{
			const Shift type = (Shift)((opcode >> 5) & 3);
			loadReg(R1, rm, pcOffset);
			if (shiftByReg)
			{
				e.loadArmReg(R3, rs);
				e.shift(type, R1, R3, needCarry ? R2 : NO_REG);
				carry = R2;
			}
			else
			{
				const u32 amount = (opcode >> 7) & 31;
				if (amount != 0)
				{
					if (needCarry)
						e.getBit(R2, R1, type == Shift::LSL ? 32 - amount : amount - 1);
					e.shift(type, R1, amount);
					carry = R2;
				}
				else if (type != Shift::LSL)
				{
					// LSR and ASR by 32, RRX
					if (needCarry)
						e.getBit(R2, R1, type == Shift::ROR ? 0 : 31);
					carry = R2;
					if (type == Shift::LSR)
						op2 = 0u;
					else if (type == Shift::ASR)
						e.shift(type, R1, 31);
					else
						e.rrx(R1);
				}
			}
		}

		Reg result = R0;
		if (op == MOV || op == MVN)
		{
			if (op2.isImm())
				e.mov(R0, op == MVN ? ~op2.imm : op2.imm);
			else
			{
				result = op2.reg;
				if (op == MVN)
					e.invert(result);
			}
		}
		else
		{
			loadReg(R0, rn, pcOffset);
			if (op == RSB || op == RSC)
			{
				if (op2.isImm())
					e.mov(R1, op2);
				result = R1;
				e.alu(op == RSB ? Alu::SUB : Alu::SBC, R1, R0, setFlags);
			}
			else
			{
				static const Alu ops[] = { Alu::AND, Alu::EOR, Alu::SUB, Alu::SUB, Alu::ADD, Alu::ADC, Alu::SBC, Alu::SBC,
						Alu::AND, Alu::EOR, Alu::SUB, Alu::ADD, Alu::ORR, Alu::ORR, Alu::BIC, Alu::BIC };
				e.alu(ops[op], R0, op2, setFlags && !logical);
			}
		}
		if (needCarry)
			e.logicFlags(result, carry);
		if (rd == RN_PC)
		{
			if (result != R0)
				e.mov(R0, result);
			e.alu(Alu::AND, R0, ~3u);
			e.dispatch();
			jumps = true;
		}
		else if (!compare)
			e.storeArmReg(rd, result);
		return true;
	}

	bool loadStore(bool& jumps)
	{
		const bool regOffset = opcode & (1 << 25);
		const bool pre = opcode & (1 << 24);
		const bool up = opcode & (1 << 23);
		const bool byte = opcode & (1 << 22);
		const bool w = opcode & (1 << 21);
		const bool load = opcode & (1 << 20);
		const bool writeBack = !pre || w;
		const int rn = (opcode >> 16) & 15;
		const int rd = (opcode >> 12) & 15;
		const int rm = opcode & 15;
		const int offset = up ? (opcode & 0xfff) : -(int)(opcode & 0xfff);

		if (rd == RN_PC && (!load || byte || (w && !pre)))
			return false;
		if (rn == RN_PC && writeBack)
			return false;
		if (regOffset && ((opcode & 0x70) != 0 || rm == RN_PC))		// only LSL
			return false;

		// R3: address
		const auto addOffset = [&]() {
			if (regOffset)
				e.alu(up ? Alu::ADD : Alu::SUB, R3, R4);
			else if (offset != 0)
				e.add(R3, R3, offset);
		};
		if (rn == RN_PC && !regOffset)
			e.mov(R3, pc + 8 + offset);
		else
		{
			loadReg(R3, rn);
			if (regOffset)
			{
				e.loadArmReg(R4, rm);
				const u32 amount = (opcode >> 7) & 31;
				if (amount != 0)
					e.shift(Shift::LSL, R4, amount);
			}
			if (pre)
				addOffset();
		}
		e.jumpIfBitSet(R3, 23, toInterpreter());

		Steps steps(*this);
		steps.access();
		if (load)
		{
			steps.internal();
			if (rd == RN_PC)
				steps.access(2);
		}
		steps.end();

		if (!load && pre && w)
			e.storeArmReg(rn, R3);
		e.mov(R1, R3);
		e.alu(Alu::AND, R1, ARAM_MASK & (byte ? ~0u : ~3u));
		if (load)
		{
			e.loadRam(R0, R1, 0, byte);
			if (!byte)
				e.rotateLoaded(R0, R3);
			if (rd != RN_PC)
				e.storeArmReg(rd, R0);
		}
		else
		{
			e.loadArmReg(R0, rd);
			e.storeRam(R1, 0, R0, byte);
		}
		if (!pre && (!load || rd != rn))
		{
			addOffset();
			e.storeArmReg(rn, R3);
		}
		else if (load && pre && w && rd != rn)
			e.storeArmReg(rn, R3);
		if (rd == RN_PC)
		{
			e.alu(Alu::AND, R0, ~3u);
			e.dispatch();
			jumps = true;
		}
		return true;
	}

	bool blockTransfer(bool& jumps)
	{
		const bool pre = opcode & (1 << 24);
		const bool up = opcode & (1 << 23);
		const bool user = opcode & (1 << 22);
		const bool writeBack = opcode & (1 << 21);
		const bool load = opcode & (1 << 20);
		const int rn = (opcode >> 16) & 15;
		const u32 list = opcode & 0xffff;
		int count = 0;
		for (int i = 0; i < 16; i++)
			count += (list >> i) & 1;
		if (user || rn == RN_PC || count == 0)
			return false;

		// R3: lowest address, R4: base
		e.loadArmReg(R4, rn);
		e.add(R3, R4, (up ? 0 : -4 * count) + (pre == up ? 4 : 0));
		e.mov(R0, R3);
		e.alu(Alu::ORR, R0, R4);
		e.jumpIfBitSet(R0, 23, toInterpreter());
		e.alu(Alu::AND, R3, ARAM_MASK & ~3u);
		e.jumpIfAbove(R3, ARAM_SIZE - 4 * count, toInterpreter());	// wraps around

		Steps steps(*this);
		steps.access(count);
		if (load)
		{
			steps.internal();
			if (list & (1 << RN_PC))
				steps.access(2);
		}
		steps.end();

		if (writeBack)
			e.add(R4, R4, up ? 4 * count : -4 * count);
		int offset = 0;
		for (int i = 0; i < 16; i++)
		{
			if (!(list & (1 << i)))
				continue;
			if (load)
			{
				e.loadRam(R0, R3, offset, false);
				if (i != RN_PC)
					e.storeArmReg(i, R0);
			}
			else
			{
				loadReg(R0, i, 12);
				e.storeRam(R3, offset, R0, false);
				if (offset == 0 && writeBack)
					// the registers that follow are stored after this
					e.storeArmReg(rn, R4);
			}
			offset += 4;
		}
		if (load && writeBack && !(list & (1 << rn)))
			e.storeArmReg(rn, R4);
		if (load && (list & (1 << RN_PC)))
		{
			e.dispatch();
			jumps = true;
		}
		return true;
	}

	// Returns false if the interpreter must run the instruction.
	// jumps: set if nothing follows
	bool instruction(bool& jumps)
	{
		switch ((opcode >> 25) & 7)
		{
		case 0:
			if ((opcode & 0x0fc000f0) == 0x00000090)
				return multiply();
			[[fallthrough]];
		case 1:
			return dataProcessing(jumps);
		case 2:
		case 3:
			return loadStore(jumps);
		case 4:
			return blockTransfer(jumps);
		case 5:	// B, BL
			{
				Steps steps(*this);
				steps.access(2);
				steps.end();
				if (opcode & (1 << 24))
					e.storeArmReg(RN_LR, pc + 4);
				jumpTo(pc + 8 + ((s32)(opcode << 8) >> 6));
				jumps = true;
				return true;
			}
		default:
			return false;
		}
	}

public:
	Compiler(Emitter& e) : e(e) {}

	void compile(u32 start)
	{
		pc = start;
		for (int count = 0; ; count++, pc += 4)
		{
			if (count > 0 && (count == MAX_INSTRUCTIONS || pc >= ARAM_SIZE
					|| (entryPoints[pc / 4] != 0 && opcodes[pc / 4] == readOpcode(pc))))
			{
				jumpTo(pc);
				break;
			}
			opcode = readOpcode(pc);
			interpretLabel = changedLabel = sampleEndLabel = -1;
			if (entryPoints[pc / 4] == 0)
				compiled.push_back(pc);
			entryPoints[pc / 4] = e.offset();
			opcodes[pc / 4] = opcode;

			e.jumpIfChanged(pc, opcode, changed());
			const u32 condition = opcode >> 28;
			const bool conditional = condition != 14;
			const Emitter::Label failed = conditional ? e.newLabel() : -1;
			if (conditional)
				e.jumpIfConditionFails(condition, failed);
			bool jumps = false;
			const bool supported = instruction(jumps);
			if (!supported)
			{
				e.jump(toInterpreter());
				jumps = true;
			}
			if (conditional)
			{
				const Emitter::Label done = jumps ? -1 : e.newLabel();
				if (!jumps)
					e.jump(done);
				e.bind(failed);
				Steps(*this).end();
				if (!jumps)
					e.bind(done);
			}
			else if (jumps && (supported || (opcode & 0x0f000000) == 0x0f000000))	// SWI
				break;
		}
		for (const Exit& exit : exits)
		{
			e.bind(exit.label);
			e.exit(exit.pc, exit.result);
		}
		for (const auto& [target, label] : targets)
		{
			e.bind(label);
			if (entryPoints[target / 4] != 0)
				e.jumpToCode(entryPoints[target / 4]);
			else
			{
				e.mov(R0, target);
				e.dispatch();
			}
		}
		e.finish();
	}
};

static void setExecutable(bool executable)
{
#ifdef TARGET_IPHONE
	if (executable)
		virtmem::region_set_exec(codeCache, CACHE_SIZE);
	else
		virtmem::region_unlock(codeCache, CACHE_SIZE);
#elif HOST_CPU == CPU_ARM64
	JITWriteProtect(executable);
#else
	virtmem::jit_set_exec(codeCache, CACHE_SIZE, executable);
#endif
}

template<typename Func>
static void emit(Func func)
{
	setExecutable(false);
	std::unique_ptr<Emitter> emitter = newEmitter(codeCache + codeSize, CACHE_SIZE - codeSize);
	func(*emitter);
	codeSize = (emitter->offset() + 15) & ~15;
	emitter.reset();
	setExecutable(true);
}

void flush()
{
	for (u32 pc : compiled)
		entryPoints[pc / 4] = 0;
	compiled.clear();
	clearUnwindInfo();
	codeSize = 0;
	emit([](Emitter& e) {
		e.runtime();
		e.finish();
	});
}

static void compile(u32 pc)
{
	if (codeSize + MAX_CODE_SIZE > CACHE_SIZE)
		flush();
	emit([pc](Emitter& e) { Compiler(e).compile(pc); });
}

Result run(State& state)
{
	for (;;)
	{
		const u32 pc = arm_Reg[R15_ARM_NEXT].I;
		if (entryPoints[pc / 4] == 0 || opcodes[pc / 4] != readOpcode(pc))
			compile(pc);
		const Result result = (Result)runCode(&state);
		if (result != Compile)
			return result;
	}
}

void init()
{
#ifdef FEAT_NO_RWX_PAGES
	bool rc = virtmem::prepare_jit_block(ARM7_TCB, CACHE_SIZE, (void **)&codeCache, &rx_offset);
#else
	bool rc = virtmem::prepare_jit_block(ARM7_TCB, CACHE_SIZE, (void **)&codeCache);
#endif
	verify(rc);
	flush();
}

void term()
{
	clearUnwindInfo();
#ifdef FEAT_NO_RWX_PAGES
	if (codeCache != nullptr)
		virtmem::release_jit_block(ARM7_TCB, codeCache, CACHE_SIZE);
#else
	if (codeCache != nullptr && codeCache != ARM7_TCB)
		virtmem::release_jit_block(codeCache, CACHE_SIZE);
#endif
	codeCache = nullptr;
}

} // namespace aica::arm::recompiler
#endif // FEAT_AREC != DYNAREC_NONE
