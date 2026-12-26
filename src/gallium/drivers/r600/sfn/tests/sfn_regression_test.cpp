#include "sfn_test_shaders.h"

#include "../sfn_instr_alugroup.h"
#include "../sfn_optimizer.h"
#include "../sfn_ra.h"
#include "../sfn_scheduler.h"
#include "../sfn_shader.h"
#include "../sfn_split_address_loads.h"

using namespace r600;
using std::ostringstream;

TEST_F(TestShaderFromNir, CombineRegisterToTexSrc)
{
   const char *shader_input =
      R"(VS
CHIPCLASS EVERGREEN
INPUT LOC:0
INPUT LOC:1
OUTPUT LOC:0 VARYING_SLOT:0 MASK:15
OUTPUT LOC:1 VARYING_SLOT:32 MASK:3
REGISTERS R1.xyzw R2.xyzw R6.y R7.x R8.y R9.x R10.y
ARRAYS A3[2].zw
SHADER
BLOCK_START
ALU MOV R10.y@free : R2.x@fully{sb} {W}
ALU MOV R9.x@free : R2.y@fully{sb} {W}
ALU MOV R8.y@free : R2.z@fully{sb} {W}
ALU MOV R7.x@free : R2.w@fully{sb} {W}
ALU MOV R6.y@free : I[0] {W}
LOOP_BEGIN
BLOCK_END
BLOCK_START
IF (( ALU PRED_SETGE_INT __.x : R6.y@free KC0[0].x {LEP} PUSH_BEFORE ))
BLOCK_END
BLOCK_START
BREAK
BLOCK_END
BLOCK_START
ENDIF
BLOCK_END
BLOCK_START
ALU INT_TO_FLT CLAMP S22.y@free{s} : R6.y@free {W}
ALU TRUNC S24.w@free{s} : S22.y@free{s} {W}
ALU FLT_TO_INT S25.x@free{s} : S24.w@free{s} {W}
ALU MOV A3[S25.x@free].z : R10.y@free {W}
ALU MOV A3[S25.x@free].w : R9.x@free {W}
ALU MUL_IEEE R5.x@free : R9.x@free I[0.5] {W}
ALU MUL_IEEE R9.x@free : R8.y@free I[0.5] {W}
ALU MUL_IEEE R8.y@free : R7.x@free I[0.5] {W}
ALU MUL_IEEE R7.x@free : R10.y@free I[0.5] {W}
ALU ADD_INT R6.y@free : R6.y@free I[1] {W}
ALU MOV R10.y@free : R5.x@free {W}
LOOP_END
BLOCK_END
BLOCK_START
ALU ADD S47.z@group{s} : A3[0].z A3[1].z {W}
ALU ADD S47.x@group{s} : A3[0].w A3[1].w {W}
EXPORT_DONE PARAM 0 S47.zx__
EXPORT_DONE POS 0 R1.xyzw
BLOCK_END)";

   auto sh = from_string(shader_input);
   split_address_loads(*sh);
   schedule(sh);
}

static int
count_alu_clauses(Shader& sh)
{
   int clauses = 0;
   for (const auto& block : sh.func())
      clauses += block->type() == Block::alu;
   return clauses;
}

/* AMD Evergreen Family Instruction Set Architecture, section 4.3 and table 4.1:
 * a group holds up to five instructions and two literal slots, so a literal in
 * a vector slot leaves the T slot usable.
 */
TEST_F(TestShaderFromNir, LiteralInVectorSlotKeepsTransSlot)
{
   const char *shader_input =
      R"(FS
CHIPCLASS EVERGREEN
PROP MAX_COLOR_EXPORTS:2
PROP COLOR_EXPORTS:2
PROP COLOR_EXPORT_MASK:255
PROP WRITE_ALL_COLORS:0
OUTPUT LOC:0 FRAG_RESULT:4 MASK:15
OUTPUT LOC:1 FRAG_RESULT:5 MASK:15
SHADER
BLOCK_START
ALU MUL_IEEE S1.x@group{s} : KC0[0].x L[0x40400000] {W}
ALU MUL_IEEE S1.y@group{s} : KC0[0].y L[0x40400000] {W}
ALU MUL_IEEE S1.z@group{s} : KC0[0].x L[0x40a00000] {W}
ALU MUL_IEEE S1.w@group{s} : KC0[0].y L[0x40a00000] {W}
ALU ADD S2.x@group{s} : KC0[0].x KC0[0].y {WL}
EXPORT PIXEL 1 S2.xxxx
EXPORT_DONE PIXEL 0 S1.xyzw
BLOCK_END)";

   auto sh = schedule(from_string(shader_input));

   std::vector<AluGroup *> groups;
   for (const auto& block : sh->func()) {
      for (const auto& instr : *block) {
         if (auto group = instr->as_alu_group())
            groups.push_back(group);
      }
   }
   ASSERT_EQ(groups.size(), 1u);

   /* The scheduler may give the T slot to a multiplication or to the ADD. */
   int multiplications = 0;
   int additions = 0;
   int vector_literals = 0;
   for (int slot = 0; slot < 5; ++slot) {
      auto alu = (*groups[0])[slot];
      ASSERT_TRUE(alu);
      EXPECT_TRUE(alu->has_alu_flag(alu_write));
      if (slot < 4)
         EXPECT_EQ(alu->dest()->chan(), slot);
      multiplications += alu->opcode() == op2_mul_ieee;
      additions += alu->opcode() == op2_add;
      vector_literals += slot < 4 && alu->src(1).as_literal();
   }
   EXPECT_EQ(multiplications, 4);
   EXPECT_EQ(additions, 1);
   EXPECT_GE(vector_literals, 3);
}

/* Used-up read ports end the clause after a partly filled group. */
TEST_F(TestShaderFromNir, ReadportExhaustionEndsClause)
{
   const char *shader_input =
      R"(FS
CHIPCLASS EVERGREEN
PROP MAX_COLOR_EXPORTS:1
PROP COLOR_EXPORTS:1
PROP COLOR_EXPORT_MASK:15
PROP WRITE_ALL_COLORS:0
OUTPUT LOC:0 FRAG_RESULT:2 MASK:15
SHADER
BLOCK_START
ALU ADD S1.x@group{s} : KC0[0].x KC0[1].x {W}
ALU ADD S1.y@group{s} : KC0[2].x KC0[3].x {W}
ALU ADD S1.z@group{s} : KC0[4].x KC0[5].x {W}
ALU ADD S1.w@group{s} : KC0[6].x KC0[7].x {WL}
EXPORT_DONE PIXEL 0 S1.xyzw
BLOCK_END)";

   auto sh = schedule(from_string(shader_input));
   EXPECT_GT(count_alu_clauses(*sh), 1);
}

/* A slot conflict leaves the clause open for the next group. */
TEST_F(TestShaderFromNir, SlotConflictKeepsClause)
{
   const char *shader_input =
      R"(FS
CHIPCLASS CAYMAN
PROP MAX_COLOR_EXPORTS:1
PROP COLOR_EXPORTS:1
PROP COLOR_EXPORT_MASK:15
PROP WRITE_ALL_COLORS:0
OUTPUT LOC:0 FRAG_RESULT:2 MASK:15
SHADER
BLOCK_START
ALU MOV S1.x@chan{s} : KC0[0].x {W}
ALU MOV S2.x@chan{s} : KC0[0].y {W}
ALU ADD S3.x@group{s} : S1.x@chan{s} S2.x@chan{s} {W}
ALU MUL S3.y@group{s} : S1.x@chan{s} S2.x@chan{s} {WL}
EXPORT_DONE PIXEL 0 S3.xyxy
BLOCK_END)";

   auto sh = schedule(from_string(shader_input));
   EXPECT_EQ(count_alu_clauses(*sh), 1);
}
