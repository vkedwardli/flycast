#include "arm7.h"
#include "arm_mem.h"
#include "arm7_rec.h"
#include "hw/aica/dsp.h"
#include "hw/aica/sgc_if.h"

namespace aica::arm
{

#define CPUReadMemoryQuick(addr) (*(u32*)&aica_ram[(addr) & ARAM_MASK])
#define CPUReadByte readMem<u8>
#define CPUReadMemory readMem<u32>
#define CPUReadHalfWord readMem<u16>
#define CPUReadHalfWordSigned(addr) ((s16)readMem<u16>(addr))

#define CPUWriteMemory writeMem<u32>
#define CPUWriteHalfWord writeMem<u16>
#define CPUWriteByte writeMem<u8>

#define reg arm_Reg
#define armNextPC reg[R15_ARM_NEXT].I

alignas(8) reg_pair arm_Reg[RN_ARM_REG_COUNT];

static void CPUSwap(u32 *a, u32 *b)
{
	u32 c = *b;
	*b = *a;
	*a = c;
}

#define N_FLAG (reg[RN_PSR_FLAGS].FLG.N)
#define Z_FLAG (reg[RN_PSR_FLAGS].FLG.Z)
#define C_FLAG (reg[RN_PSR_FLAGS].FLG.C)
#define V_FLAG (reg[RN_PSR_FLAGS].FLG.V)

bool armIrqEnable;
bool armFiqEnable;
int armMode;

bool Arm7Enabled = false;

u8 cpuBitsSet[256];

static void CPUSwitchMode(int mode, bool saveState);
static void CPUUpdateFlags();
static void CPUSoftwareInterrupt(int comment);
static void CPUUndefinedException();

// How long an instruction takes in cycles of the AICA's clock, 512 of which make one sample. Measured on a Dreamcast:
// 8 for each memory access, fetching the instruction included. An internal cycle takes 8 while voices play, else 4.
u32 instructionCycles(u32 opcode)
{
	constexpr u32 ACCESS = 8;
	constexpr u32 INTERNAL = 4;
	constexpr u32 JUMP = 2 * ACCESS;	// two more instructions are fetched
	const bool load = opcode & (1 << 20);
	const bool toPC = (opcode & 0xf000) == 0xf000;

	switch ((opcode >> 25) & 7)
	{
	case 0:
	case 1:
		if ((opcode & 0x0fc000f0) == 0x00000090)	// MUL, MLA: 8 bits of the multiplier per cycle
		{
			u32 rs = reg[(opcode >> 8) & 15].I;
			if ((s32)rs < 0)
				rs = ~rs;
			return ACCESS + INTERNAL * (1 + (rs > 0xff) + (rs > 0xffff) + (rs > 0xffffff) + ((opcode >> 21) & 1));
		}
		if ((opcode & 0x0fb00ff0) == 0x01000090)	// SWP
			return 3 * ACCESS;
		{
			const bool noResult = (opcode & 0x01800000) == 0x01000000;	// comparisons, MRS and MSR
			const bool shiftByReg = (opcode & 0x02000010) == 0x00000010;
			return ACCESS + (shiftByReg ? INTERNAL : 0) + (toPC && !noResult ? JUMP : 0);
		}
	case 2:	// LDR, STR
	case 3:
		return 2 * ACCESS + (load ? INTERNAL + (toPC ? JUMP : 0) : 0);
	case 4:	// LDM, STM
		{
			const u32 regs = cpuBitsSet[opcode & 0xff] + cpuBitsSet[(opcode >> 8) & 0xff];
			return (regs + 1) * ACCESS + (load ? INTERNAL + ((opcode & 0x8000) ? JUMP : 0) : 0);
		}
	default:	// B, BL, SWI
		return ACCESS + JUMP;
	}
}

// Executes one instruction. reg[15] must be its address + 8, armNextPC its address + 4.
static void execute(u32 opcode)
{
#define NO_OPCODE_READ
#ifndef _MSC_VER
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#endif
#include "arm-new.h"
#ifndef _MSC_VER
#pragma GCC diagnostic pop
#endif
#undef NO_OPCODE_READ
}

// Bit n: the condition is met when NZCV is n
constexpr u16 conditions[16] = {
	0xf0f0, 0x0f0f,		// EQ, NE
	0xcccc, 0x3333,		// CS, CC
	0xff00, 0x00ff,		// MI, PL
	0xaaaa, 0x5555,		// VS, VC
	0x0c0c, 0xf3f3,		// HI, LS
	0xaa55, 0x55aa,		// GE, LT
	0x0a05, 0xf5fa,		// GT, LE
	0xffff, 0x0000		// AL, never
};

static bool conditionPassed(u32 opcode) {
	return (conditions[opcode >> 28] >> reg[RN_PSR_FLAGS].FLG.NZCV) & 1;
}

//
// The time instructions take, in cycles of which 512 make one sample. All of this was measured on a Dreamcast.
//
constexpr int SAMPLE = 512;
constexpr int ACCESS = 8;		// a memory access, fetching an instruction included
constexpr int INTERNAL = 4;		// a step without memory access
constexpr int LAST_WRITE = 500;	// a write that ends later counts for the next sample
static int runUntil;

Timing timing;
// Bit n: a voice or the DSP uses the sound memory at cycle 8n, or 8n + 4
static u64 busySlots[2];

// An internal step that ends right at the end of a sample takes longer if the accesses were off the 8 cycle grid
static inline void waitAfterInternal(Timing& t)
{
	if (t.internal && t.offGrid && !t.registerLoad && (t.now == 0 || t.now == SAMPLE))
		t.now += 4;
}

static bool slotBusy(int now) {
	return (busySlots[(now >> 2) & 1] >> ((now >> 3) & 63)) & 1;
}

static void accessAt(Timing& t, int now, bool toRegister)
{
	t.beforeLast = t.last;
	t.last = now;
	t.offGrid = now & 7;
	t.registerLoad = toRegister;
	t.internal = false;
	t.now = now + ACCESS;
}

// An access near the start or the end of a sample, or one that has to wait
static void slowAccess(Timing& t, bool toRegister)
{
	waitAfterInternal(t);
	int now = t.now;
	// Voices and the DSP go first. If they take every slot, go on after a whole sample.
	for (const int last = now + SAMPLE; ; now += 4)
	{
		// an access can't cross the end of a sample
		if (now < 0 && now + ACCESS > 0)
			now = 0;
		else if (now < SAMPLE && now + ACCESS > SAMPLE)
			now = SAMPLE;
		if (toRegister || now >= last || !slotBusy(now))
			break;
	}
	accessAt(t, now, toRegister);
}

static inline void access(Timing& t, int count, bool toRegister = false)
{
	for (; count > 0; count--)
	{
		if (t.now > 0 && t.now <= SAMPLE - ACCESS && (toRegister || !slotBusy(t.now)))
			accessAt(t, t.now, toRegister);
		else
			slowAccess(t, toRegister);
	}
}

static inline void internal(Timing& t, int count)
{
	for (; count > 0; count--)
	{
		waitAfterInternal(t);
		t.beforeLast = t.last;
		t.last = t.now;
		t.internal = true;
		t.now += INTERNAL;
	}
}

// MUL, MLA and SWP: interrupts are seen one step later
static inline void hiddenStep(Timing& t)
{
	t.beforeLast = t.last;
	t.last = t.now;
}

static u32 dataAddress(u32 opcode)
{
	const u32 rn = (opcode >> 16) & 15;
	u32 addr = reg[rn].I;
	if (((opcode >> 25) & 7) == 4 || !(opcode & (1 << 24)))	// LDM, STM, post-indexed
		return addr;
	u32 offset = opcode & 0xfff;
	if (opcode & (1 << 25))
		offset = (opcode & 0x60) == 0 ? reg[opcode & 15].I << ((opcode >> 7) & 31) : 0;
	return (opcode & (1 << 23)) ? addr + offset : addr - offset;
}

// Everything after the fetch of an instruction whose condition is met
static inline void spendTime(Timing& t, u32 opcode)
{
	const bool load = opcode & (1 << 20);
	const bool toPC = (opcode & 0xf000) == 0xf000;

	switch ((opcode >> 25) & 7)
	{
	case 0:
		if ((opcode & 0x90) == 0x90)
		{
			if ((opcode & 0x0fc000f0) == 0x00000090)		// MUL, MLA: 8 bits of the multiplier per step
			{
				u32 rs = reg[(opcode >> 8) & 15].I;
				if ((s32)rs < 0)
					rs = ~rs;
				internal(t, 1 + (rs > 0xff) + (rs > 0xffff) + (rs > 0xffffff));
				hiddenStep(t);
				break;
			}
			if ((opcode & 0x0fb00ff0) == 0x01000090)		// SWP
			{
				access(t, 2);
				hiddenStep(t);
				break;
			}
		}
		if (opcode & 0x10)		// shift by register
			internal(t, 1);
		[[fallthrough]];
	case 1:
		if (toPC && (opcode & 0x01800000) != 0x01000000)	// not for comparisons, MRS and MSR
			access(t, 2);
		break;
	case 2:	// LDR, STR
	case 3:
		{
			const u32 addr = dataAddress(opcode) & 0x00ffffff;
			const bool toRegister = addr >= 0x00800000;
			if (toRegister && (addr & 0x7fff) >= 0x2c00 && (addr & 0x7fff) < 0x3000)
			{
				// reset and interrupt registers are faster
				internal(t, 1);
				break;
			}
			access(t, 1, toRegister);
			if (load)
			{
				internal(t, 1);
				if (toPC)
					access(t, 2);
			}
		}
		break;
	case 4:	// LDM, STM
		access(t, cpuBitsSet[opcode & 0xff] + cpuBitsSet[(opcode >> 8) & 0xff], (dataAddress(opcode) & 0x00800000) != 0);
		if (load)
		{
			internal(t, 1);
			if (opcode & 0x8000)
				access(t, 2);
		}
		break;
	default:	// B, BL, SWI: two more instructions are fetched
		access(t, 2);
		break;
	}
}

static u64 rotateLeft(u64 v, int n) {
	return (v << n) | (v >> (64 - n));
}

static void runSample()
{
	runUntil = LAST_WRITE;
	// Voice v uses the memory at cycle 8 + 8v, DSP step s at 64 + 4s
	const u64 voices = rotateLeft(sgc::memoryUse(), 1);
	const u64 evenSteps = rotateLeft(dsp::memoryUse(false), 8);
	const u64 oddSteps = rotateLeft(dsp::memoryUse(true), 8);
	// Near the end of a sample some steps take a second slot: 109 at 0, 110 and 113 at 500, 111 at 504
	busySlots[0] = voices | evenSteps | ((oddSteps >> 62) & 1) | (oddSteps & (1ull << 63));
	busySlots[1] = oddSteps | ((evenSteps >> 1) & (1ull << 62)) | ((oddSteps & 1) << 62);
	Timing t = timing;
	if (e68k_out != t.line)
	{
		t.line = e68k_out;
		t.lineSince = 0;
	}
	for (;;)
	{
		if (t.line && t.fiqEnabled && t.beforeLast >= t.lineSince + 8)
		{
			CPUFiq();
			access(t, 3);
			t.fiqEnabled = false;
			continue;
		}
		const u32 pc = armNextPC;
		const u32 opcode = *(u32 *)&aica_ram[pc & (ARAM_MASK & ~3)];
		const Timing before = t;
		const bool passed = conditionPassed(opcode);
		access(t, 1);
		if (passed)
			spendTime(t, opcode);
		if (t.now > runUntil)
		{
			// it ends in the next sample
			t = before;
			break;
		}
		t.fiqEnabled = armFiqEnable;	// a change takes effect one instruction later
		reg[15].I = pc + 8;
		armNextPC = pc + 4;
		if (passed)
		{
			execute((opcode & 0x0fffffff) | 0xe0000000);
			if (e68k_out != t.line)
			{
				t.line = e68k_out;
				t.lineSince = t.now;
			}
		}
	}
	timing = t;
	timing.now -= SAMPLE;
	timing.last -= SAMPLE;
	timing.beforeLast -= SAMPLE;
	timing.lineSince = std::max(timing.lineSince - SAMPLE, -SAMPLE);
}

// The time comes out of the next sample
void avoidRaceCondition()
{
	runUntil = std::max(runUntil, timing.now + 100);
}

void run(u32 samples)
{
	for (u32 i = 0; i < samples; i++)
	{
		if (Arm7Enabled)
			runSample();
		timeStep();
	}
}

void staticInit()
{
	for (std::size_t i = 0; i < std::size(cpuBitsSet); i++)
	{
		int count = 0;
		for (int j = 0; j < 8; j++)
			if (i & (1 << j))
				count++;

		cpuBitsSet[i] = count;
	}
}
OnLoad _staticInit(staticInit);

void init()
{
#if FEAT_AREC != DYNAREC_NONE
	recompiler::init();
#endif
	reset();
}

void term()
{
#if FEAT_AREC != DYNAREC_NONE
	recompiler::term();
#endif
}

static void CPUSwitchMode(int mode, bool saveState)
{
	CPUUpdateCPSR();

	switch(armMode)
	{
	case 0x10:
	case 0x1F:
		reg[R13_USR].I = reg[13].I;
		reg[R14_USR].I = reg[14].I;
		reg[RN_SPSR].I = reg[RN_CPSR].I;
		break;
	case 0x11:
		CPUSwap(&reg[R8_FIQ].I, &reg[8].I);
		CPUSwap(&reg[R9_FIQ].I, &reg[9].I);
		CPUSwap(&reg[R10_FIQ].I, &reg[10].I);
		CPUSwap(&reg[R11_FIQ].I, &reg[11].I);
		CPUSwap(&reg[R12_FIQ].I, &reg[12].I);
		reg[R13_FIQ].I = reg[13].I;
		reg[R14_FIQ].I = reg[14].I;
		reg[SPSR_FIQ].I = reg[RN_SPSR].I;
		break;
	case 0x12:
		reg[R13_IRQ].I  = reg[13].I;
		reg[R14_IRQ].I  = reg[14].I;
		reg[SPSR_IRQ].I =  reg[RN_SPSR].I;
		break;
	case 0x13:
		reg[R13_SVC].I  = reg[13].I;
		reg[R14_SVC].I  = reg[14].I;
		reg[SPSR_SVC].I =  reg[RN_SPSR].I;
		break;
	case 0x17:
		reg[R13_ABT].I  = reg[13].I;
		reg[R14_ABT].I  = reg[14].I;
		reg[SPSR_ABT].I =  reg[RN_SPSR].I;
		break;
	case 0x1b:
		reg[R13_UND].I  = reg[13].I;
		reg[R14_UND].I  = reg[14].I;
		reg[SPSR_UND].I =  reg[RN_SPSR].I;
		break;
	}

	u32 CPSR = reg[RN_CPSR].I;
	u32 SPSR = reg[RN_SPSR].I;

	switch(mode)
	{
	case 0x10:
	case 0x1F:
		reg[13].I = reg[R13_USR].I;
		reg[14].I = reg[R14_USR].I;
		reg[RN_CPSR].I = SPSR;
		break;
	case 0x11:
		CPUSwap(&reg[8].I, &reg[R8_FIQ].I);
		CPUSwap(&reg[9].I, &reg[R9_FIQ].I);
		CPUSwap(&reg[10].I, &reg[R10_FIQ].I);
		CPUSwap(&reg[11].I, &reg[R11_FIQ].I);
		CPUSwap(&reg[12].I, &reg[R12_FIQ].I);
		reg[13].I = reg[R13_FIQ].I;
		reg[14].I = reg[R14_FIQ].I;
		if(saveState)
			reg[RN_SPSR].I = CPSR;
		else
			reg[RN_SPSR].I = reg[SPSR_FIQ].I;
		break;
	case 0x12:
		reg[13].I = reg[R13_IRQ].I;
		reg[14].I = reg[R14_IRQ].I;
		reg[RN_CPSR].I = SPSR;
		if(saveState)
			reg[RN_SPSR].I = CPSR;
		else
			reg[RN_SPSR].I = reg[SPSR_IRQ].I;
		break;
	case 0x13:
		reg[13].I = reg[R13_SVC].I;
		reg[14].I = reg[R14_SVC].I;
		reg[RN_CPSR].I = SPSR;
		if(saveState)
			reg[RN_SPSR].I = CPSR;
		else
			reg[RN_SPSR].I = reg[SPSR_SVC].I;
		break;
	case 0x17:
		reg[13].I = reg[R13_ABT].I;
		reg[14].I = reg[R14_ABT].I;
		reg[RN_CPSR].I = SPSR;
		if(saveState)
			reg[RN_SPSR].I = CPSR;
		else
			reg[RN_SPSR].I = reg[SPSR_ABT].I;
		break;
	case 0x1b:
		reg[13].I = reg[R13_UND].I;
		reg[14].I = reg[R14_UND].I;
		reg[RN_CPSR].I = SPSR;
		if(saveState)
			reg[RN_SPSR].I = CPSR;
		else
			reg[RN_SPSR].I = reg[SPSR_UND].I;
		break;
	default:
		// An illegal mode causes the processor to enter an unrecoverable state
		ERROR_LOG(AICA_ARM, "Unsupported ARM mode %02x", mode);
		Arm7Enabled = false;
		break;
	}
	armMode = mode;
	CPUUpdateFlags();
	CPUUpdateCPSR();
}

void CPUUpdateCPSR()
{
	reg_pair CPSR;

	CPSR.I = reg[RN_CPSR].I & 0x40;

	CPSR.PSR.NZCV = reg[RN_PSR_FLAGS].FLG.NZCV;

	if (!armFiqEnable)
		CPSR.I |= 0x40;
	if(!armIrqEnable)
		CPSR.I |= 0x80;

	CPSR.PSR.M = armMode;
	
	reg[RN_CPSR].I = CPSR.I;
}

static void CPUUpdateFlags()
{
	u32 CPSR = reg[RN_CPSR].I;

	reg[RN_PSR_FLAGS].FLG.NZCV = reg[RN_CPSR].PSR.NZCV;

	armIrqEnable = (CPSR & 0x80) ? false : true;
	armFiqEnable = (CPSR & 0x40) ? false : true;
	update_armintc();
}

static void CPUSoftwareInterrupt(int comment)
{
	u32 PC = reg[R15_ARM_NEXT].I+4;
	CPUSwitchMode(0x13, true);
	reg[14].I = PC;
	
	armIrqEnable = false;
	armNextPC = 0x08;
}

static void CPUUndefinedException()
{
	WARN_LOG(AICA_ARM, "arm7: CPUUndefinedException(). SOMETHING WENT WRONG");
	u32 PC = reg[R15_ARM_NEXT].I+4;
	CPUSwitchMode(0x1b, true);
	reg[14].I = PC;
	armIrqEnable = false;
	armNextPC = 0x04;
}

void reset()
{
	INFO_LOG(AICA_ARM, "AICA ARM Reset");
#if FEAT_AREC != DYNAREC_NONE
	recompiler::flush();
#endif
	aica_interr = false;
	aica_reg_L = 0;
	e68k_out = false;
	e68k_reg_L = 0;
	e68k_reg_M = 0;
	e68k_inService = 0;

	Arm7Enabled = false;
	timing = {};
	// clean registers
	memset(&arm_Reg[0], 0, sizeof(arm_Reg));

	armMode = 0x13;

	reg[13].I = 0x03007F00;
	reg[15].I = 0x0000000;
	reg[RN_CPSR].I = 0x00000000;
	reg[R13_IRQ].I = 0x03007FA0;
	reg[R13_SVC].I = 0x03007FE0;
	armIrqEnable = true;      
	armFiqEnable = false;
	update_armintc();

	C_FLAG = V_FLAG = N_FLAG = Z_FLAG = false;

	// disable FIQ
	reg[RN_CPSR].I |= 0x40;

	CPUUpdateCPSR();

	armNextPC = reg[15].I;
	reg[15].I += 4;
}

void CPUFiq()
{
	u32 PC = reg[R15_ARM_NEXT].I+4;
	CPUSwitchMode(0x11, true);
	reg[14].I = PC;
	armIrqEnable = false;
	armFiqEnable = false;
	update_armintc();

	armNextPC = 0x1c;
}

/*
	--Seems like aica has 3 interrupt controllers actualy (damn lazy sega ..)
	The "normal" one (the one that exists on scsp) , one to emulate the 68k intc , and , 
	of course , the arm7 one

	The output of the sci* bits is input to the e68k , and the output of e68k is inputed into the FIQ
	pin on arm7
*/


void enable(bool enabled)
{
	if(!Arm7Enabled && enabled)
		reset();
	
	Arm7Enabled=enabled;
}

void update_armintc()
{
	reg[INTR_PEND].I=e68k_out && armFiqEnable;
}

#if FEAT_AREC != DYNAREC_NONE
//
// Used by ARM7 Recompiler
//
namespace recompiler {

//Emulate a single arm op, passed in opcode
void DYNACALL interpret(u32 opcode)
{
	reg[CYCL_CNT].I -= instructionCycles(opcode);
	execute(opcode);
}

template<u32 Pd>
void DYNACALL MSR_do(u32 v, u32 mask)
{
	if (Pd)
	{
		if(armMode > 0x10 && armMode < 0x1f) /* !=0x10 ?*/
		{
			u32 newValue = reg[RN_SPSR].I;
			if (mask & 1)
				newValue = (newValue & 0xFFFFFF00) | (v & 0x000000FF);
			if (mask & 2)
				newValue = (newValue & 0xFFFF00FF) | (v & 0x0000FF00);
			if (mask & 4)
				newValue = (newValue & 0xFF00FFFF) | (v & 0x00FF0000);
			if (mask & 8)
				newValue = (newValue & 0x00FFFFFF) | (v & 0xFF000000);
			reg[RN_SPSR].I = newValue;
		}
	}
	else
	{
		CPUUpdateCPSR();
	
		u32 newValue = reg[RN_CPSR].I;
		if(armMode > 0x10)
		{
			if (mask & 1)
				newValue = (newValue & 0xFFFFFF00) | (v & 0x000000FF);
			if (mask & 2)
				newValue = (newValue & 0xFFFF00FF) | (v & 0x0000FF00);
			if (mask & 4)
				newValue = (newValue & 0xFF00FFFF) | (v & 0x00FF0000);
		}
		if (mask & 8)
			newValue = (newValue & 0x00FFFFFF) | (v & 0xFF000000);
		newValue |= 0x10;
		if(armMode > 0x10)
		{
			CPUSwitchMode(newValue & 0x1f, false);
		}
		reg[RN_CPSR].I = newValue;
		CPUUpdateFlags();
	}
}
template void DYNACALL MSR_do<0>(u32 v, u32 mask);
template void DYNACALL MSR_do<1>(u32 v, u32 mask);

} // namespace recompiler
#endif	// FEAT_AREC != DYNAREC_NONE

} // namespace aica::arm
