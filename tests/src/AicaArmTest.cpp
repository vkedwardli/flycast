#include "types.h"

#if FEAT_AREC != DYNAREC_NONE
#include "hw/arm7/arm7.h"
#include "hw/arm7/arm_mem.h"
#include "hw/aica/aica.h"
#include "hw/aica/aica_if.h"
#include "emulator.h"
#include "serialize.h"

#include "gtest/gtest.h"

#include <array>
#include <vector>

static const u32 N_FLAG = 1 << 31;
static const u32 Z_FLAG = 1 << 30;
static const u32 C_FLAG = 1 << 29;
static const u32 V_FLAG = 1 << 28;
static const u32 NZCV_MASK = N_FLAG | Z_FLAG | C_FLAG | V_FLAG;


namespace aica::arm {

extern bool useRecompiler;

class AicaArmTest : public ::testing::Test {
protected:
	void SetUp() override
	{
		emu.init(DC_PLATFORM_DREAMCAST);
		Arm7Enabled = true;
	}

	void TearDown() override {
		useRecompiler = true;
		emu.term();
	}

	void PrepareOp(u32 op)
	{
		PrepareOps(1, &op);
	}

	void PrepareOps(int count, u32 *ops)
	{
		for (u32 i = 0; i < 0x1400; i += 4)
			*(u32*)&aica_ram[i] = 0xeafffffe;	// b .
		memcpy(&aica_ram[0x1000], ops, count * 4);
	}

	// The state of the processor, its memory, the voices and the DSP
	static void save(std::vector<u8>& state)
	{
		if (state.empty())
		{
			Serializer size;
			aica::serialize(size);
			state.resize(size.size());
		}
		Serializer ser(state.data(), state.size());
		aica::serialize(ser);
	}

	static void restore(const std::vector<u8>& state)
	{
		Deserializer deser(state.data(), state.size());
		aica::deserialize(deser);
	}

	// Runs one sample in the interpreter, then the same one in the recompiler
	void RunBoth()
	{
		save(before);
		restore(before);
		useRecompiler = false;
		run(1);
		arm_Reg[RN_PC].I = 0;	// set by each instruction
		save(interpreter);
		std::array<u32, RN_ARM_REG_COUNT> regs;
		memcpy(regs.data(), arm_Reg, sizeof(regs));
		const Timing time = timing;

		restore(before);
		useRecompiler = true;
		run(1);
		arm_Reg[RN_PC].I = 0;
		save(recompiler);
		for (size_t i = 0; i < regs.size(); i++)
			ASSERT_EQ(regs[i], arm_Reg[i].I) << "r" << i;
		ASSERT_EQ(time.now, timing.now);
		ASSERT_EQ(time.last, timing.last);
		ASSERT_EQ(time.beforeLast, timing.beforeLast);
		ASSERT_TRUE(interpreter == recompiler);
	}

	void RunOp()
	{
		arm_Reg[R15_ARM_NEXT].I = 0x1000;
		timing = {};
		timing.now = 8;		// the recompiler can run the first instruction
		RunBoth();
	}
	void ResetNZCV()
	{
		arm_Reg[RN_PSR_FLAGS].I &= ~NZCV_MASK;
	}

	std::vector<u8> before, interpreter, recompiler;
};
#define ASSERT_NZCV_EQ(expected) ASSERT_EQ(arm_Reg[RN_PSR_FLAGS].I & NZCV_MASK, (expected));

TEST_F(AicaArmTest, ArithmeticOpsTest)
{
	PrepareOp(0xe0810002);	// add r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0xbaad0000;
	arm_Reg[2].I = 0x0000cafe;
	arm_Reg[RN_PSR_FLAGS].I |= NZCV_MASK;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xbaadcafe);
	ASSERT_NZCV_EQ(NZCV_MASK);

	PrepareOp(0xe0810000);	// add r0, r1, r0
	arm_Reg[0].I = 11;
	arm_Reg[1].I = 22;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 33);

	PrepareOp(0xe0410002);	// sub r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0xbaadcafe;
	arm_Reg[2].I = 0x0000cafe;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xbaad0000);
	ASSERT_NZCV_EQ(NZCV_MASK);

	PrepareOp(0xe0410000);	// sub r0, r1, r0
	arm_Reg[0].I = 11;
	arm_Reg[1].I = 22;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 11);

	PrepareOp(0xe0910002);	// adds r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0x80000000;
	arm_Reg[2].I = 0x80000000;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	ASSERT_NZCV_EQ(Z_FLAG | C_FLAG | V_FLAG);	// Z,C,V

	PrepareOp(0xe0510002);	// subs r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0xbaadcafe;
	arm_Reg[2].I = 0x0000cafe;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xbaad0000);
	ASSERT_NZCV_EQ(N_FLAG | C_FLAG);	// N,C
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0xbaadcafe;
	arm_Reg[2].I = 0xbaadcafe;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	ASSERT_NZCV_EQ(Z_FLAG | C_FLAG);	// Z,C
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0x80000000;
	arm_Reg[2].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x7fffffff);
	ASSERT_NZCV_EQ(C_FLAG | V_FLAG);	// C,V
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0xffffffff;
	arm_Reg[2].I = 0xffffffff;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	ASSERT_NZCV_EQ(Z_FLAG | C_FLAG);	// Z,C

	PrepareOp(0xe0b10002);	// adcs r0, r1, r2
	arm_Reg[RN_PSR_FLAGS].I &= ~NZCV_MASK;
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 3);
	ASSERT_NZCV_EQ(0);	//
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG; // set C
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 4);
	ASSERT_NZCV_EQ(0);	//

	// from armwrestler
	PrepareOp(0xe0d22002);	// sbcs r2,r2,r2
	ResetNZCV();
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG;	// set C
	arm_Reg[2].I = 0xFFFFFFFF;
	RunOp();
	ASSERT_EQ(arm_Reg[2].I, 0);
	ASSERT_NZCV_EQ(Z_FLAG | C_FLAG);

	// from armwrestler
	PrepareOp(0xe2d22000);	// sbcs r2,r2,#0
	ResetNZCV();
	arm_Reg[2].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[2].I, -1);
	ASSERT_NZCV_EQ(N_FLAG);

	PrepareOp(0xe0d10002);	// sbcs r0, r1, r2
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, -2);
	ASSERT_NZCV_EQ(N_FLAG);	// N

	PrepareOp(0xe0710002);	// rsbs r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	ASSERT_NZCV_EQ(C_FLAG);	// C, confirmed by interpreter and online arm sim

	PrepareOp(0xe0f10002);	// rscs r0, r1, r2
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	ASSERT_NZCV_EQ(Z_FLAG | C_FLAG);	// Z,C
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG; // C set
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	ASSERT_NZCV_EQ(C_FLAG);	// C

	PrepareOp(0xe1500001);	// cmp r0, r1
	ResetNZCV();
	arm_Reg[0].I = 2;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_NZCV_EQ(C_FLAG);	// C

	PrepareOp(0xe1700001);	// cmn r0, r1
	ResetNZCV();
	arm_Reg[0].I = 2;
	arm_Reg[1].I = -1;
	RunOp();
	ASSERT_NZCV_EQ(C_FLAG);	// C
}

TEST_F(AicaArmTest, LogicOpsTest)
{
	PrepareOp(0xe1a00001);	// mov r0, r1
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0xbaadcafe;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xbaadcafe);

	PrepareOp(0xe3c100ff);	// bic r0, r1, 0xff
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0xffff;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xff00);

	PrepareOp(0xe0010002);	// and r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0xff0f;
	arm_Reg[2].I = 0xf0f0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xf000);

	PrepareOp(0xe0010000);	// and r0, r1, r0
	arm_Reg[0].I = 0xf0f0f0f0;
	arm_Reg[1].I = 0xffffffff;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xf0f0f0f0);

	PrepareOp(0xe1a00251);	// asr r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0xfffffff8;
	arm_Reg[2].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xfffffffe);

	PrepareOp(0xe1a00241); // asr r0, r1, 4
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0x0ffffff0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x00ffffff);

	PrepareOp(0xe0210002);	// eor r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0xffff0000;
	arm_Reg[2].I = 0xf0f0f0f0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x0f0ff0f0);

	PrepareOp(0xe0210000);	// eor r0, r1, r0
	arm_Reg[0].I = 0xf0f0f0f0;
	arm_Reg[1].I = 0xffffffff;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x0f0f0f0f);

	PrepareOp(0xe1810000);	// orr r0, r1, r0
	arm_Reg[0].I = 0xf0f0f0f0;
	arm_Reg[1].I = 0x0f0f0f0f;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xffffffff);

	PrepareOp(0xe1a00211);	// lsl r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 8;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x100);

	PrepareOp(0xe1a00231);	// lsr r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0x100;
	arm_Reg[2].I = 4;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x10);

	PrepareOp(0xe1a00271);	// ror r0, r1, r2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0x12345678;
	arm_Reg[2].I = 16;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x56781234);

	PrepareOp(0xe1300001);	// teq r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_NZCV_EQ(0);
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG | V_FLAG;	// set C,V
	arm_Reg[0].I = 1;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_NZCV_EQ(Z_FLAG | C_FLAG | V_FLAG);	// Z,C,V

	PrepareOp(0xe1100001);	// tst r0, r1
	ResetNZCV();
	arm_Reg[0].I = 1;
	arm_Reg[1].I = 2;
	RunOp();
	ASSERT_NZCV_EQ(0x40000000);	// Z
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG | V_FLAG;	// set C,V
	arm_Reg[0].I = 3;
	arm_Reg[1].I = 2;
	RunOp();
	ASSERT_NZCV_EQ(C_FLAG | V_FLAG);	// C,V
}

TEST_F(AicaArmTest, Operand2ImmTest)
{
	PrepareOp(0xe2810003);	// add r0, r1, #3
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 4);

	PrepareOp(0xe2a10003);	// adc r0, r1, #3
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 5);

	PrepareOp(0xe2410003);	// sub r0, r1, #3
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 7;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 4);

	PrepareOp(0xe2610003);	// rsb r0, r1, #3
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 2);

	PrepareOp(0xe2c10003);	// sbc r0, r1, #3
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 10;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 6);

	PrepareOp(0xe2e10010);	// rsc r0, r1, #16
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 6;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 9);

	PrepareOp(0xe3500010);	// cmp r0, #16
	ResetNZCV();
	arm_Reg[0].I = 16;
	RunOp();
	ASSERT_NZCV_EQ(Z_FLAG | C_FLAG);

	PrepareOp(0xe3700001);	// cmn r0, #1
	ResetNZCV();
	arm_Reg[0].I = 0xffffffff;
	RunOp();
	ASSERT_NZCV_EQ(Z_FLAG | C_FLAG);

	PrepareOp(0xe2010001);	// and r0, r1, #1
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 3;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);

	PrepareOp(0xe3810001);	// orr r0, r1, #1
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 3);

	PrepareOp(0xe2210001);	// eor r0, r1, #1
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 3;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 2);

	PrepareOp(0xe3c10001);	// bic r0, r1, #1
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 3;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 2);

	PrepareOp(0xe3100001);	// tst r0, #1
	ResetNZCV();
	arm_Reg[0].I = 2;
	RunOp();
	ASSERT_NZCV_EQ(Z_FLAG);
	ResetNZCV();
	arm_Reg[0].I = 1;
	RunOp();
	ASSERT_NZCV_EQ(0);

	PrepareOp(0xe3300001);	// teq r0, #1
	ResetNZCV();
	arm_Reg[0].I = 1;
	RunOp();
	ASSERT_NZCV_EQ(Z_FLAG);
	ResetNZCV();
	arm_Reg[0].I = 2;
	RunOp();
	ASSERT_NZCV_EQ(0);

	PrepareOp(0xe2522001);	// subs r2, #1
	ResetNZCV();
	arm_Reg[2].I = 1;
	RunOp();
	ASSERT_NZCV_EQ(Z_FLAG | C_FLAG);
	ResetNZCV();
	arm_Reg[2].I = 2;
	RunOp();
	ASSERT_NZCV_EQ(C_FLAG);
	ResetNZCV();
	arm_Reg[2].I = 0;
	RunOp();
	ASSERT_NZCV_EQ(N_FLAG);
}

TEST_F(AicaArmTest, Operand2ShiftImmTest)
{
	PrepareOp(0xe0810202);	// add r0, r1, r2, LSL #4
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x21);

	PrepareOp(0xe0810142); // add r0, r1, r2, ASR #2
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = -8;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, -1);

	PrepareOp(0xe08100a2); // add r0, r1, r2, LSR #1
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x80000000;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x40000001);

	PrepareOp(0xe0810862); // add r0, r1, r2, ROR #16
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x56771234;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x12345678);

	PrepareOp(0xe0810062);	// add r0, r1, r2, RRX
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x22222221;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x11111111);
	ASSERT_NZCV_EQ(0);	//

	PrepareOp(0xe1910062);	// orrs r0, r1, r2, RRX
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG;	// set C
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x22222221;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x91111111);
	ASSERT_NZCV_EQ(N_FLAG | C_FLAG); // N,C

	// When an Operand2 constant is used with the instructions MOVS, MVNS, ANDS, ORRS, ORNS, EORS, BICS, TEQ or TST, the carry flag is updated to bit[31] of the constant,
	// if the constant is greater than 255 and can be produced by shifting an 8-bit value.
	PrepareOp(0xe3b00102);	// movs r0, #0x80000000
	ResetNZCV();
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x80000000);
	ASSERT_NZCV_EQ(N_FLAG | C_FLAG); // N,C

	PrepareOp(0xe3f00000);	// mvns r0, #0
	arm_Reg[RN_PSR_FLAGS].I &= ~NZCV_MASK;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xffffffff);
	ASSERT_NZCV_EQ(N_FLAG); // N
}

TEST_F(AicaArmTest, Operand2RegShiftTest)
{
	PrepareOp(0xe1810312);	// orr r0, r1, r2, LSL r3
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x10;
	arm_Reg[3].I = 8;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x1001);

	PrepareOp(0xe1810352);	// orr r0, r1, r2, ASR r3
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x80000000;
	arm_Reg[3].I = 30;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xffffffff);

	PrepareOp(0xe1810332);	// orr r0, r1, r2, LSR r3
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x80000000;
	arm_Reg[3].I = 30;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 3);

	PrepareOp(0xe1810372);	// orr r0, r1, r2, ROR r3
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x43208765;
	arm_Reg[3].I = 16;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x87654321);

	PrepareOp(0xe1b0431f);	// movs r4, r15, lsl r3
	ResetNZCV();
	arm_Reg[3].I = 0;
	arm_Reg[4].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[4].I, 0x1000 + 12);
	ASSERT_NZCV_EQ(0);

	PrepareOp(0xe1b0400f);	// movs r4, r15, lsl #0
	ResetNZCV();
	arm_Reg[3].I = 0;
	arm_Reg[4].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[4].I, 0x1000 + 8);
	ASSERT_NZCV_EQ(0);
}

TEST_F(AicaArmTest, CarryTest)
{
	PrepareOp(0xe1910022); // orrs r0, r1, r2, LSR #32
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x80000000;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	ASSERT_NZCV_EQ(C_FLAG); // C

	PrepareOp(0xe1910822); // orrs r0, r1, r2, LSR #16
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x80008000;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x8001);
	ASSERT_NZCV_EQ(C_FLAG); // C

	PrepareOp(0xe1910042); // orrs r0, r1, r2, ASR #32
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x80000000;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xffffffff);
	ASSERT_NZCV_EQ(N_FLAG | C_FLAG); // N,C

	PrepareOp(0xe1910842); // orrs r0, r1, r2, ASR #16
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x00008000;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	ASSERT_NZCV_EQ(C_FLAG); // C
	arm_Reg[RN_PSR_FLAGS].I &= ~NZCV_MASK;
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x00004000;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	ASSERT_NZCV_EQ(0); //

	PrepareOp(0xe1910802); // orrs r0, r1, r2, LSL #16
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	arm_Reg[2].I = 0x00010001;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x10001);
	ASSERT_NZCV_EQ(C_FLAG); // C
}

TEST_F(AicaArmTest, MemoryTest)
{
	PrepareOp(0xe5910004); // ldr r0, [r1, #4]
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0x10000;
	*(u32*)&aica_ram[0x10004] = 0xbaadcafe;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xbaadcafe);

	PrepareOp(0xe5010008); // str r0, [r1, #-8]
	arm_Reg[0].I = 0xbaadcafe;
	arm_Reg[1].I = 0x10008;
	*(u32*)&aica_ram[0x10000] = 0;
	RunOp();
	ASSERT_EQ(*(u32*)&aica_ram[0x10000], 0xbaadcafe);

	PrepareOp(0xe5b10004);	// ldr r0, [r1, #4]!
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0x10000;
	*(u32*)&aica_ram[0x10004] = 0xbaadcafe;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xbaadcafe);
	ASSERT_EQ(arm_Reg[1].I, 0x10004);

	PrepareOp(0xe4110004);	// ldr r0, [r1], #-4
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0x10004;
	*(u32*)&aica_ram[0x10004] = 0xbaadcafe;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xbaadcafe);
	ASSERT_EQ(arm_Reg[1].I, 0x10000);

	PrepareOp(0xe4900004);	// ldr r0, [r0], #4
	arm_Reg[0].I = 0x10004;
	*(u32*)&aica_ram[0x10004] = 0xbaadcafe;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xbaadcafe);

	PrepareOp(0xe5b00004);	// ldr r0, [r0, #4]!
	arm_Reg[0].I = 0x10000;
	*(u32*)&aica_ram[0x10000] = 0xbaadcafe;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0xbaadcafe);

	PrepareOp(0xe51f0004);	// ldr r0, [r15, #-4]
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);

	PrepareOp(0xe79000a4);	// ldr r0, [r0, r4, LSR #1]
	arm_Reg[0].I = 0x1003;
	arm_Reg[4].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);

	PrepareOp(0xe7900084);	// ldr r0, [r0, r4, LSL #1]
	arm_Reg[0].I = 0x1002;
	arm_Reg[4].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);

	PrepareOp(0xe7900024);	// ldr r0, [r0, r4, LSR #32]
	arm_Reg[0].I = 0x1004;
	arm_Reg[4].I = 0x12345678;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);
	ASSERT_EQ(arm_Reg[4].I, 0x12345678);

	PrepareOp(0xe7900044);	// ldr r0, [r0, r4, ASR #32]
	arm_Reg[0].I = 0x1005;
	arm_Reg[4].I = 0x80000000;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);
	ASSERT_EQ(arm_Reg[4].I, 0x80000000);

	PrepareOp(0xe7920002);	// ldr r0,[r2,r2]
	arm_Reg[0].I = 5;
	arm_Reg[2].I = 0x1004 / 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);
	ASSERT_EQ(arm_Reg[2].I, 0x1004 / 2);

	PrepareOp(0xe7920063);	// ldr r0,[r2,r3, rrx]
	ResetNZCV();
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG;	// set C
	arm_Reg[0].I = 5;
	arm_Reg[2].I = 0x1006;
	arm_Reg[3].I = -4;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);
	ASSERT_EQ(arm_Reg[2].I, 0x1006);
	ASSERT_EQ(arm_Reg[3].I, -4);

	// unaligned read
	PrepareOp(0xe7900002);	// ldr r0,[r0,r2]
	arm_Reg[0].I = 0x1004;
	arm_Reg[2].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, (*(u32*)&aica_ram[0x1004]) >> 16 | (*(u32*)&aica_ram[0x1004]) << 16);
	ASSERT_EQ(arm_Reg[2].I, 2);

	PrepareOp(0xe69000a4);	// ldr r0,[r0],r4, lsr #1
	arm_Reg[0].I = 0x1004;
	arm_Reg[4].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);
	ASSERT_EQ(arm_Reg[4].I, 2);

	PrepareOp(0xe6920104);	// ldr r0,[r2],r4, lsl #2
	arm_Reg[0].I = 0;
	arm_Reg[2].I = 0x1004;
	arm_Reg[4].I = 2;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);
	ASSERT_EQ(arm_Reg[2].I, 0x1004 + 8);
	ASSERT_EQ(arm_Reg[4].I, 2);

	PrepareOp(0xe6920000);	// ldr r0,[r2],r0
	arm_Reg[0].I = 123;
	arm_Reg[2].I = 0x1004;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);
	ASSERT_EQ(arm_Reg[2].I, 0x1004 + 123);

	PrepareOp(0xe6920043);	// ldr r0,[r2],r3, asr #32
	arm_Reg[0].I = 0;
	arm_Reg[2].I = 0x1004;
	arm_Reg[3].I = 0xc0000000;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);
	ASSERT_EQ(arm_Reg[2].I, 0x1004 - 1);
	ASSERT_EQ(arm_Reg[3].I, 0xc0000000);

	PrepareOp(0xe6920063);	// ldr r0,[r2],r3, rrx
	ResetNZCV();
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG;	// set C
	arm_Reg[0].I = 5;
	arm_Reg[2].I = 0x1004;
	arm_Reg[3].I = 0xfffffffc;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, *(u32*)&aica_ram[0x1004]);
	ASSERT_EQ(arm_Reg[2].I, 0x1002);
	ASSERT_NZCV_EQ(C_FLAG); // C
	ASSERT_EQ(arm_Reg[3].I, 0xfffffffc);

	// unaligned read
	PrepareOp(0xe6900002);	// ldr r0,[r0],r2
	arm_Reg[0].I = 0x1006;
	arm_Reg[2].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, (*(u32*)&aica_ram[0x1004]) >> 16 | (*(u32*)&aica_ram[0x1004]) << 16);
	ASSERT_EQ(arm_Reg[2].I, 1);

	// conditional with write-back, false condition
	PrepareOp(0x04910004);	// ldreq r0, [r1], #4
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 0x1004;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	ASSERT_EQ(arm_Reg[1].I, 0x1004);

}

TEST_F(AicaArmTest, PcRelativeTest)
{
	PrepareOp(0xe38f0010);	// orr r0, r15, #16
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x1008 + 16);

	PrepareOp(0xe180011f); // orr r0, r15, LSL r1
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0x100C << 1);

	PrepareOp(0xe28f5c7d); // add r5, r15, #32000
	arm_Reg[5].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[5].I, 32000 + 0x1008);
}

TEST_F(AicaArmTest, ConditionalTest)
{
	PrepareOp(0x01a00001);	// moveq r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	arm_Reg[RN_PSR_FLAGS].I |= Z_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);

	PrepareOp(0x11a00001);	// movne r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	arm_Reg[RN_PSR_FLAGS].I |= Z_FLAG;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);

	PrepareOp(0x21a00001);	// movcs r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);

	PrepareOp(0x31a00001);	// movcc r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);

	PrepareOp(0x41a00001);	// movmi r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	arm_Reg[RN_PSR_FLAGS].I |= N_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);

	PrepareOp(0x51a00001);	// movpl r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	arm_Reg[RN_PSR_FLAGS].I |= N_FLAG;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);

	PrepareOp(0x61a00001);	// movvs r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	arm_Reg[RN_PSR_FLAGS].I |= V_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);

	PrepareOp(0x71a00001);	// movvc r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	arm_Reg[RN_PSR_FLAGS].I |= V_FLAG;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);

	PrepareOp(0x81a00001);	// movhi r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	arm_Reg[RN_PSR_FLAGS].I |= Z_FLAG;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);

	PrepareOp(0x91a00001);	// movls r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	arm_Reg[RN_PSR_FLAGS].I |= C_FLAG;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	arm_Reg[RN_PSR_FLAGS].I = Z_FLAG;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);

	PrepareOp(0xa1a00001);	// movge r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	arm_Reg[RN_PSR_FLAGS].I |= N_FLAG;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	arm_Reg[RN_PSR_FLAGS].I |= V_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);

	PrepareOp(0xb1a00001);	// movlt r0, r1
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	arm_Reg[RN_PSR_FLAGS].I |= N_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	arm_Reg[RN_PSR_FLAGS].I |= V_FLAG;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);

	PrepareOp(0xc1a00001);	// movgt r0, r1
	// Z==0 && N==V
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	ResetNZCV();
	arm_Reg[RN_PSR_FLAGS].I |= Z_FLAG;
	arm_Reg[0].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	ResetNZCV();
	arm_Reg[RN_PSR_FLAGS].I |= V_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	arm_Reg[RN_PSR_FLAGS].I |= N_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);

	PrepareOp(0xd1a00001);	// movle r0, r1
	// Z==1 || N!=V
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[1].I = 1;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
	arm_Reg[RN_PSR_FLAGS].I |= Z_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	ResetNZCV();
	arm_Reg[0].I = 0;
	arm_Reg[RN_PSR_FLAGS].I |= V_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 1);
	arm_Reg[0].I = 0;
	arm_Reg[RN_PSR_FLAGS].I |= N_FLAG;
	RunOp();
	ASSERT_EQ(arm_Reg[0].I, 0);
}

TEST_F(AicaArmTest, JumpTest)
{
	PrepareOp(0xea00003e);	// b +248
	RunOp();
	ASSERT_EQ(arm_Reg[R15_ARM_NEXT].I, 0x1100);

	PrepareOp(0xeb00003e);	// bl +248
	arm_Reg[14].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[R15_ARM_NEXT].I, 0x1100);
	ASSERT_EQ(arm_Reg[14].I, 0x1004);

	PrepareOp(0xe1a0f000);	// mov pc, r0
	arm_Reg[0].I = 0x100;
	RunOp();
	ASSERT_EQ(arm_Reg[R15_ARM_NEXT].I, 0x100);

	PrepareOp(0xc1a0f000);	// movgt pc, r0
	ResetNZCV();
	arm_Reg[RN_PSR_FLAGS].I |= N_FLAG;
	arm_Reg[0].I = 0x100;
	RunOp();
	ASSERT_EQ(arm_Reg[R15_ARM_NEXT].I, 0x1004);
	ResetNZCV();
	RunOp();
	ASSERT_EQ(arm_Reg[R15_ARM_NEXT].I, 0x100);

	PrepareOp(0xe590f000); // ldr r15, [r0]
	arm_Reg[0].I = 0x10000;
	*(u32*)&aica_ram[0x10000] = 0xbaadcafc;
	*(u32*)&aica_ram[0xbaadcafc & ARAM_MASK] = 0xeafffffe;	// b .
	RunOp();
	ASSERT_EQ(arm_Reg[R15_ARM_NEXT].I, 0xbaadcafc);

	PrepareOp(0x1b00003e);	// blne +248
	ResetNZCV();
	arm_Reg[14].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[R15_ARM_NEXT].I, 0x1100);
	ASSERT_EQ(arm_Reg[14].I, 0x1004);
	ResetNZCV();
	arm_Reg[RN_PSR_FLAGS].I |= Z_FLAG;
	arm_Reg[14].I = 0;
	RunOp();
	ASSERT_EQ(arm_Reg[R15_ARM_NEXT].I, 0x1004);
	ASSERT_EQ(arm_Reg[14].I, 0);
}

TEST_F(AicaArmTest, LdmStmTest)
{
	PrepareOp(0xe8bd8000);	// ldm sp!, {pc}
	arm_Reg[13].I = 0x1100;
	*(u32*)&aica_ram[0x1100] = 0x1234;
	RunOp();
	ASSERT_EQ(arm_Reg[R15_ARM_NEXT].I, 0x1234);

	PrepareOp(0xe92d8000);	// stmdb sp!, {pc}
	arm_Reg[13].I = 0x1104;
	RunOp();
	ASSERT_EQ(arm_Reg[13].I, 0x1100);
	ASSERT_EQ(*(u32*)&aica_ram[0x1100], 0x1000 + 12);
}

TEST_F(AicaArmTest, RegAllocTest)
{
	u32 ops[] = {
			0xe3a00000,	// mov r0, #0
			0xe3a01001,	// mov r1, #1
			0xe3a02002,	// mov r2, #2
			0xe3a03003,	// mov r3, #3
			0xe3a04004,	// mov r4, #4
			0xe3a05005,	// mov r5, #5
			0xe3a06006,	// mov r6, #6
			0xe0800001,	// add r0, r0, r1
			0xe0811002,	// add r1, r1, r2
			0xe0822003,	// add r2, r2, r3
			0xe0833004,	// add r3, r3, r4
			0xe0844005,	// add r4, r4, r5
			0xe0855006,	// add r5, r5, r6
			0xe0866000,	// add r6, r6, r0
	};
	PrepareOps(std::size(ops), ops);
	for (int i = 0; i < 15; i++)
		arm_Reg[i].I = 0;

	RunOp();

	ASSERT_EQ(arm_Reg[0].I, 1);
	ASSERT_EQ(arm_Reg[1].I, 3);
	ASSERT_EQ(arm_Reg[2].I, 5);
	ASSERT_EQ(arm_Reg[3].I, 7);
	ASSERT_EQ(arm_Reg[4].I, 9);
	ASSERT_EQ(arm_Reg[5].I, 11);
	ASSERT_EQ(arm_Reg[6].I, 7);
}

TEST_F(AicaArmTest, ConditionRegAllocTest)
{
	u32 ops1[] = {
			0x03a0004d,	// moveq r0, #77
			0xe1a01000	// mov r1, r0
	};
	PrepareOps(std::size(ops1), ops1);
	arm_Reg[0].I = 22;
	arm_Reg[1].I = 22;
	ResetNZCV();

	RunOp();

	ASSERT_EQ(arm_Reg[0].I, 22);
	ASSERT_EQ(arm_Reg[1].I, 22);

	u32 ops2[] = {
			0x01a01000,	// moveq r1, r0
			0xe1a02000	// mov r2, r0
	};
	PrepareOps(std::size(ops2), ops2);
	arm_Reg[0].I = 22;
	arm_Reg[1].I = 0;
	arm_Reg[2].I = 0;
	ResetNZCV();

	RunOp();

	ASSERT_EQ(arm_Reg[0].I, 22);
	ASSERT_EQ(arm_Reg[1].I, 0);
	ASSERT_EQ(arm_Reg[2].I, 22);
}

// The steps and the results of the next two tests come from a Dreamcast
TEST_F(AicaArmTest, InterruptLineTest)
{
	const auto level = [] { return (int)readReg<u8>(REG_L); };
	const auto end = [] { writeReg<u8>(REG_M, 1); };

	reset();
	// level 2 comes while level 1 is in service
	interruptChange(1);
	ASSERT_TRUE(e68k_out);
	ASSERT_EQ(1, level());
	ASSERT_FALSE(e68k_out);
	ASSERT_EQ(1, level());
	interruptChange(2);
	ASSERT_TRUE(e68k_out);
	ASSERT_EQ(2, level());
	ASSERT_FALSE(e68k_out);
	end();
	ASSERT_TRUE(e68k_out);	// still pending
	ASSERT_EQ(2, level());
	ASSERT_FALSE(e68k_out);
	interruptChange(1);
	end();
	ASSERT_FALSE(e68k_out);	// level 1 is still in service
	interruptChange(0);
	end();
	ASSERT_FALSE(e68k_out);

	// level 2 comes before level 1 is read
	interruptChange(1);
	interruptChange(2);
	ASSERT_EQ(1, level());
	ASSERT_TRUE(e68k_out);
	ASSERT_EQ(2, level());
	ASSERT_FALSE(e68k_out);
	interruptChange(0);
	end();
	end();

	// a lower level has to wait
	interruptChange(2);
	ASSERT_EQ(2, level());
	interruptChange(1);
	ASSERT_FALSE(e68k_out);
	end();
	ASSERT_TRUE(e68k_out);
	ASSERT_EQ(1, level());
	interruptChange(0);
	end();

	// the line stays up until the level is read, even if nothing is pending any more
	interruptChange(1);
	interruptChange(0);
	ASSERT_TRUE(e68k_out);
	end();
	ASSERT_TRUE(e68k_out);
	ASSERT_EQ(1, level());
	ASSERT_FALSE(e68k_out);

	// a reset forgets the interrupt in service
	interruptChange(1);
	ASSERT_FALSE(e68k_out);
	reset();
	ASSERT_EQ(0, level());
	interruptChange(1);
	ASSERT_TRUE(e68k_out);
	reset();
}

TEST_F(AicaArmTest, InterruptLevelTest)
{
	constexpr u16 TIMER_A_INT = 1 << 6;
	constexpr u16 TIMER_B_INT = 1 << 7;
	const auto levelOf = [](u16 level1, u16 level2, u16 pending) {
		reset();
		writeReg<u16>(SCIEB_addr, 0);
		writeReg<u16>(SCIRE_addr, 0x7ff);
		writeReg<u16>(SCILV0_addr, level1);
		writeReg<u16>(SCILV1_addr, level2);
		writeReg<u16>(SCILV2_addr, 0);
		SCIPD->full = pending;
		writeReg<u16>(SCIEB_addr, TIMER_A_INT | TIMER_B_INT);
		return e68k_out ? (int)readReg<u8>(REG_L) : -1;
	};
	// the highest level comes first
	ASSERT_EQ(2, levelOf(TIMER_A_INT, TIMER_B_INT, TIMER_A_INT | TIMER_B_INT));
	ASSERT_EQ(2, levelOf(TIMER_B_INT, TIMER_A_INT, TIMER_A_INT | TIMER_B_INT));
	ASSERT_EQ(1, levelOf(TIMER_A_INT, TIMER_B_INT, TIMER_A_INT));
	// level 0 is no interrupt
	ASSERT_EQ(-1, levelOf(0, TIMER_B_INT, TIMER_A_INT));
	reset();
}

// Cycles of the AICA's clock, measured on a Dreamcast
// Measured on a Dreamcast
TEST_F(AicaArmTest, MidiOutputTest)
{
	constexpr u32 MIDI_OUT = 1 << 9;
	const auto flag = [] { return (readAicaReg<u32>(0x28a0) & MIDI_OUT) != 0; };
	const auto status = [] { return (readAicaReg<u32>(0x2808) >> 11) & 3; };	// 1: empty, 2: full

	Arm7Enabled = false;
	ASSERT_FALSE(flag());
	// the voice number next to it is no MIDI data
	writeAicaReg<u8>(0x280d, 5);
	timeStep();
	ASSERT_FALSE(flag());
	// one byte leaves the queue at once
	writeAicaReg<u8>(0x280c, 0);
	ASSERT_EQ(status(), 0u);
	timeStep();
	ASSERT_TRUE(flag());
	ASSERT_EQ(status(), 1u);
	// it stays cleared
	writeAicaReg<u32>(0x28a4, MIDI_OUT);
	for (int i = 0; i < 100; i++)
		timeStep();
	ASSERT_FALSE(flag());
	// four bytes fit, each of them takes 14 samples
	for (int i = 0; i < 6; i++)
		writeAicaReg<u16>(0x280c, 0);
	ASSERT_EQ(status(), 2u);
	for (int i = 0; i < 1 + 3 * 14; i++)
	{
		ASSERT_FALSE(flag());
		timeStep();
	}
	ASSERT_TRUE(flag());
	ASSERT_EQ(status(), 1u);
	// a write cancels it
	writeAicaReg<u8>(0x280c, 0);
	ASSERT_FALSE(flag());
}

// Envelope and end of a sound, as read on a Dreamcast
TEST_F(AicaArmTest, VoiceTest)
{
	constexpr u32 V = 5 * 0x80;
	u32 state, level;
	const auto read = [&] {
		const u32 r = readAicaReg<u32>(0x2810);
		state = (r >> 13) & 3;
		level = r & 0x1fff;
	};
	const auto run = [&](int samples) {
		for (int i = 0; i < samples; i++)
			timeStep();
		read();
	};
	const auto start = [&](bool loop, u32 env1, u32 env2, u32 pitch = 0) {
		writeAicaReg<u32>(V + 0x14, 0x1f);
		writeAicaReg<u32>(V, 0x8000);
		run(600);
		ASSERT_EQ(0x1fffu, level);
		writeAicaReg<u32>(V + 4, 0);
		writeAicaReg<u32>(V + 8, 0);
		writeAicaReg<u32>(V + 0xc, 1000);
		writeAicaReg<u32>(V + 0x10, env1);
		writeAicaReg<u32>(V + 0x14, env2);
		writeAicaReg<u32>(V + 0x18, pitch);
		writeAicaReg<u32>(V, 0xc080 | (loop ? 0x200 : 0));
		timeStep();
		read();
	};
	Arm7Enabled = false;
	writeAicaReg<u8>(0x280d, 5);

	// attack rate 48: 1/16 of the rest every second sample
	start(true, 24, 0x1f | 15 << 10);
	ASSERT_EQ(0x280u, level);
	std::vector<u32> levels;
	while (levels.size() < 6)
	{
		const u32 last = level;
		run(1);
		if (level != last)
			levels.push_back(level);
	}
	ASSERT_EQ((std::vector<u32>{ 0x257, 0x231, 0x20d, 0x1ec, 0x1cd, 0x1b0 }), levels);

	// decay 2 of rate 28: one level in 64 samples
	start(true, 0x1f | 14 << 11, 0x1f | 15 << 10);
	run(100);
	ASSERT_EQ(2u, state);
	const u32 before = level;
	run(6400);
	ASSERT_EQ(before + 100, level);

	// rate 0 doesn't move, even at a high pitch
	start(true, 0x1f, 0x1f | 14 << 10, 0x3800);
	run(20000);
	ASSERT_EQ(0u, level);

	// a loop start behind the loop end: from there on LSA - LEA is added once per sample
	const auto position = [] { return readAicaReg<u32>(0x2814); };
	start(true, 0x1f, 0x1f);
	writeAicaReg<u32>(V + 8, 600);
	writeAicaReg<u32>(V + 0xc, 300);
	while (position() < 599)
		timeStep();
	for (u32 expected : { 600, 901, 1202, 1503 })
	{
		timeStep();
		ASSERT_EQ(expected, position());
	}

	// a sound can be seen at its end for one sample, and its KYONB stays set
	start(false, 0x1f, 0x1f);
	while (position() < 998)
		timeStep();
	for (u32 expected : { 999, 1000, 0, 0 })
	{
		timeStep();
		ASSERT_EQ(expected, position());
		ASSERT_EQ(0x4000u, readAicaReg<u32>(V) & 0x4000);
	}

	// the envelope goes on after the end of the sound
	start(false, 0x1f, 0x1f);
	run(1100);
	ASSERT_EQ(2u, state);
	ASSERT_EQ(0u, level);
	ASSERT_EQ(0u, readAicaReg<u32>(0x2814));
	// it can't start again without a key off
	writeAicaReg<u32>(V, 0xc080);
	run(10);
	ASSERT_EQ(0u, readAicaReg<u32>(0x2814));
	// off and on within a sample does nothing
	writeAicaReg<u32>(V, 0x8080);
	writeAicaReg<u32>(V, 0xc080);
	run(10);
	ASSERT_EQ(0u, readAicaReg<u32>(0x2814));
	writeAicaReg<u32>(V, 0x8080);
	run(5);
	ASSERT_EQ(3u, state);
	writeAicaReg<u32>(V, 0xc080);
	run(10);
	ASSERT_NE(0u, readAicaReg<u32>(0x2814));
}

TEST_F(AicaArmTest, InstructionTimeTest)
{
	// cycles per round of a loop with this instruction in it
	const auto measure = [this](u32 op) {
		u32 ops[] = { op, 0xe28cc001, 0xeafffffc };		// add r12, r12, #1; b 0x1000
		int rounds[2];
		for (bool rec : { false, true })
		{
			PrepareOps(std::size(ops), ops);
			arm_Reg[R15_ARM_NEXT].I = 0x1000;
			arm_Reg[1].I = 0x10000;
			arm_Reg[12].I = 0;
			timing = {};
			useRecompiler = rec;
			run(1000);
			rounds[rec] = arm_Reg[12].I;
		}
		EXPECT_EQ(rounds[0], rounds[1]);
		return (512000 + rounds[0] / 2) / rounds[0] - 32;
	};
	EXPECT_EQ(8, measure(0xe0800002));	// add r0, r0, r2
	EXPECT_EQ(12, measure(0xe0800312));	// add r0, r0, r2, lsl r3
	EXPECT_EQ(20, measure(0xe5910000));	// ldr r0, [r1]
	EXPECT_EQ(16, measure(0xe5810000));	// str r0, [r1]
	EXPECT_EQ(24, measure(0xe1010092));	// swp r0, r2, [r1]
	EXPECT_EQ(8, measure(0xe10f0000));	// mrs r0, cpsr
	EXPECT_EQ(44, measure(0xe891001d));	// ldmia r1, {r0, r2-r4}
	EXPECT_EQ(40, measure(0xe881001d));	// stmia r1, {r0, r2-r4}
	arm_Reg[2].I = 5;
	EXPECT_EQ(12, measure(0xe0000291));	// mul r0, r1, r2
	arm_Reg[2].I = 0x12345678;
	EXPECT_EQ(24, measure(0xe0000291));
}

// What a Dreamcast does. The status saved for the current mode is 0x500000d3.
TEST_F(AicaArmTest, HardwareTest)
{
	constexpr u32 C = 1 << 29;
	constexpr u32 Z = 1 << 30;
	constexpr u32 N = 1u << 31;
	constexpr u32 NZCV = 0xf0000000;
	constexpr u32 DATA = 0x3010;
	constexpr u32 PC = 0x1000;
	const struct {
		u32 op;
		u32 flags;
		int reg;		// this register or, if -1, the memory at address
		u32 address;
		u32 value;
		u32 newFlags;
	} tests[] = {
		{ 0xe581f000, 0, -1, DATA, PC + 12, 0 },			// str pc, [r1]
		{ 0xe5c1f000, 0, -1, DATA, 0x100 | ((PC + 12) & 0xff), 0 },	// strb pc, [r1]
		{ 0xe8818000, 0, -1, DATA, PC + 12, 0 },			// stmia r1, {pc}
		{ 0xe5a11004, 0, -1, DATA + 4, DATA, 0 },			// str r1, [r1, #4]!
		{ 0xe5a11004, 0, 1, 0, DATA + 4, 0 },
		{ 0xe7a11003, 0, -1, DATA + 4, DATA, 0 },			// str r1, [r1, r3]!
		{ 0xe4811004, 0, -1, DATA, DATA, 0 },				// str r1, [r1], #4
		{ 0xe5b11004, 0, 1, 0, 0xa6b7c8d5, 0 },				// ldr r1, [r1, #4]!
		{ 0xe8a10003, 0, -1, DATA + 4, DATA + 8, 0 },			// stmia r1!, {r0, r1}
		{ 0xe1b03274, 0, 3, 0, 0x12345678, 0 },				// movs r3, r4, ror r2
		{ 0xe1b03274, NZCV, 3, 0, 0x12345678, NZCV & ~(N | Z) },
		{ 0xe1b03270, 0, 3, 0, 0x80000001, N },				// movs r3, r0, ror r2
		{ 0xe1b03570, 0, 3, 0, 0x80000001, N | C },			// movs r3, r0, ror r5
		{ 0xe1b03770, 0, 3, 0, 0xc0000000, N | C },			// movs r3, r0, ror r7
		{ 0xe1d130b0, 0, 3, 0, 0x0e, 0 },				// ldrh r3, [r1]: swpb r3, r0, [r1]
		{ 0xe1d130b0, 0, -1, DATA, 0x101, 0 },
		{ 0xe19130b2, 0, 3, 0, 0x10e, 0 },				// ldrh r3, [r1, r2]: swp r3, r2, [r1]
		{ 0xe19130b2, 0, -1, DATA, 0, 0 },
		{ 0xe0834590, 0, 3, 0, 0, 0 },					// umull r4, r3, r0, r5
		{ 0xe0834590, 0, 4, 0, 0x12345678, 0 },
		{ 0xe0434590, 0, 3, 0, 0, 0 },
		{ 0xe351f000, 0, 1, 0, DATA, 0x50000000 },			// cmpp r1, #0
		{ 0xe331f000, NZCV, 1, 0, DATA, 0x50000000 },			// teqp r1, #0
		{ 0xe311f000, 0, 1, 0, DATA, 0x50000000 },			// tstp r1, #0
		{ 0xe371f000, 0, 1, 0, DATA, 0x50000000 },			// cmnp r1, #0
		{ 0xe151f001, 0, 1, 0, DATA, 0x50000000 },			// cmpp r1, r1
		{ 0xe25ff004, NZCV, 1, 0, DATA, 0x50000000 },			// subs pc, pc, #4
		{ 0xe10f3000, NZCV, 3, 0, 0xf00000d3, NZCV },			// mrs r3, cpsr
	};
	const u32 regs[] = { 0x80000001, DATA, 0, 4, 0x12345678, 32, DATA + 3, 33 };
	for (const auto& test : tests)
	{
		reset();
		Arm7Enabled = true;
		PrepareOp(test.op);
		for (size_t i = 0; i < std::size(regs); i++)
			arm_Reg[i].I = regs[i];
		arm_Reg[RN_SPSR].I = 0x500000d3;
		arm_Reg[RN_PSR_FLAGS].I = test.flags;
		*(u32 *)&aica_ram[DATA] = 0x10e;
		*(u32 *)&aica_ram[DATA + 4] = 0xa6b7c8d5;
		arm_Reg[R15_ARM_NEXT].I = PC;
		timing = {};
		timing.now = 8;
		RunBoth();
		const u32 value = test.reg >= 0 ? arm_Reg[test.reg].I : *(u32 *)&aica_ram[test.address];
		EXPECT_EQ(test.value, value) << std::hex << test.op;
		EXPECT_EQ(PC + 4, arm_Reg[R15_ARM_NEXT].I) << std::hex << test.op;	// endless loop
		EXPECT_EQ(test.newFlags, arm_Reg[RN_PSR_FLAGS].I & NZCV_MASK) << std::hex << test.op;
	}
}

// The interpreter is the reference: the recompiler must do the same at the same time, whatever the program
TEST_F(AicaArmTest, RandomProgramTest)
{
	u32 seed = 1;
	const auto random = [&seed]() {
		seed ^= seed << 13;
		seed ^= seed >> 17;
		seed ^= seed << 5;
		return seed;
	};
	constexpr u32 CODE = 0x1000;
	constexpr int LENGTH = 64;
	for (int program = 0; program < 500; program++)
	{
		// DSP steps that read memory delay the processor
		const u32 density = random() % 5;
		for (u32 i = 0; i < 128; i++)
			writeAicaReg<u16>(0x3400 + i * 16 + 8, density != 0 && random() % 4 < density - 1 ? 0x2000 : 0);
		for (u32 i = 0; i < 0x20000; i += 4)
			*(u32 *)&aica_ram[i] = 0xeafffffe;
		for (int i = 0; i < LENGTH; i++)
		{
			u32 op = random();
			if (random() % 4 != 0)
				op = (op & 0x0fffffff) | 0xe0000000;
			switch (random() % 8)
			{
			case 0:		// multiplication
				op = (op & 0xf03fff0f) | 0x90;
				break;
			case 1:		// short branch
				op = (op & 0xf1000000) | 0x0a000000 | ((random() % LENGTH - i - 2) & 0xffffff);
				break;
			case 2:		// loads and stores
			case 3:
				op = (op & 0xf3f0f0ff) | 0x04000000 | ((random() % 5) << 16);
				if (random() & 1)
					op |= 1 << 24;
				break;
			case 4:		// block transfers
				op = (op & 0xf1b0ffff) | 0x08000000 | ((random() % 5) << 16);
				if (random() % 4)
					op &= ~0xf000;
				break;
			case 5:
				break;
			default:	// data processing
				op &= 0xf3ffffff;
				if (random() % 16)
					op &= ~0x8000;		// not to the PC
				break;
			}
			*(u32 *)&aica_ram[CODE + i * 4] = op;
		}
		reset();
		Arm7Enabled = true;
		for (int i = 0; i < 15; i++)
			arm_Reg[i].I = i < 5 ? 0x8000 + random() % 0x4000 : random() >> (random() % 32);
		if (random() % 4 == 0)
			arm_Reg[4].I = 0x802d00;	// interrupt registers
		if (random() % 8 == 0)
			arm_Reg[3].I = CODE + (random() % LENGTH) * 4;	// changes the program
		if (random() % 16 == 0)
			arm_Reg[2].I = ARAM_SIZE - random() % 64;
		arm_Reg[RN_PSR_FLAGS].I = random() & NZCV_MASK;
		arm_Reg[R15_ARM_NEXT].I = CODE;
		armFiqEnable = random() & 1;
		for (int sample = 0; sample < 8; sample++)
		{
			if (random() % 3 == 0)
				interruptChange(random() % 8);
			RunBoth();
			ASSERT_FALSE(HasFatalFailure()) << "program " << program << " sample " << sample;
		}
	}
}
}
#endif
